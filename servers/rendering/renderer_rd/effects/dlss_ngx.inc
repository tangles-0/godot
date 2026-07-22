// Native NVIDIA NGX Vulkan backend for Linux.

namespace RendererRD {

class DLSSContextInner : public DLSSContext {
public:
	NVSDK_NGX_Handle *feature = nullptr;
	Size2i internal_size;
	Size2i target_size;
	NVSDK_NGX_PerfQuality_Value quality = NVSDK_NGX_PerfQuality_Value_DLAA;
	float world_to_view[16] = {};
	float view_to_clip[16] = {};

	DLSSContextInner(Size2i p_internal_size, Size2i p_target_size) :
			internal_size(p_internal_size),
			target_size(p_target_size) {
		const float ratio = float(p_internal_size.x) / float(MAX(1, p_target_size.x));
		if (ratio >= 0.83f) {
			quality = NVSDK_NGX_PerfQuality_Value_DLAA;
		} else if (ratio >= 0.62f) {
			quality = NVSDK_NGX_PerfQuality_Value_MaxQuality;
		} else if (ratio >= 0.54f) {
			quality = NVSDK_NGX_PerfQuality_Value_Balanced;
		} else if (ratio >= 0.41f) {
			quality = NVSDK_NGX_PerfQuality_Value_MaxPerf;
		} else {
			quality = NVSDK_NGX_PerfQuality_Value_UltraPerformance;
		}
	}

	~DLSSContextInner() override {
		if (feature != nullptr && NGXContext::get().is_initialized()) {
			NVSDK_NGX_VULKAN_ReleaseFeature(feature);
		}
		feature = nullptr;
	}
};

} // namespace RendererRD

static NVSDK_NGX_Resource_VK _ngx_resource_from_texture(RID p_texture, bool p_read_write) {
	RD::TextureFormat texture_format = RD::get_singleton()->texture_get_format(p_texture);
	VkImage image = (VkImage)RD::get_singleton()->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE, p_texture);
	VkImageView image_view = (VkImageView)RD::get_singleton()->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE_VIEW, p_texture);
	VkFormat format = (VkFormat)RD::get_singleton()->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE_DATA_FORMAT, p_texture);

	VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	switch (format) {
		case VK_FORMAT_D16_UNORM:
		case VK_FORMAT_X8_D24_UNORM_PACK32:
		case VK_FORMAT_D32_SFLOAT:
			aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
			break;
		case VK_FORMAT_D16_UNORM_S8_UINT:
		case VK_FORMAT_D24_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT:
			aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
			break;
		default:
			break;
	}

	VkImageSubresourceRange range = {};
	range.aspectMask = aspect;
	range.baseMipLevel = 0;
	range.levelCount = texture_format.mipmaps;
	range.baseArrayLayer = 0;
	range.layerCount = texture_format.array_layers;
	return NVSDK_NGX_Create_ImageView_Resource_VK(
			image_view,
			image,
			range,
			format,
			texture_format.width,
			texture_format.height,
			p_read_write);
}

static void _ngx_matrix_from_projection(const Projection &p_projection, float *r_values) {
	for (int row = 0; row < 4; row++) {
		for (int column = 0; column < 4; column++) {
			r_values[row * 4 + column] = p_projection.columns[column][row];
		}
	}
}

static NVSDK_NGX_Result _ngx_create_ray_reconstruction(
		RendererRD::DLSSContextInner *p_context,
		VkCommandBuffer p_command_buffer,
		bool p_reverse_depth) {
	NVSDK_NGX_Parameter *parameters = (NVSDK_NGX_Parameter *)NGXContext::get().get_capability_parameters();
	ERR_FAIL_NULL_V(parameters, NVSDK_NGX_Result_FAIL_NotInitialized);

	NVSDK_NGX_DLSSD_Create_Params create_params = {};
	create_params.InWidth = p_context->internal_size.x;
	create_params.InHeight = p_context->internal_size.y;
	create_params.InTargetWidth = p_context->target_size.x;
	create_params.InTargetHeight = p_context->target_size.y;
	create_params.InPerfQualityValue = p_context->quality;
	create_params.InFeatureCreateFlags =
			NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
			NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
			(p_reverse_depth ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
	create_params.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;
	create_params.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_HW;
	create_params.InEnableOutputSubrects = false;

	return NGX_VULKAN_CREATE_DLSSD_EXT1(
			(VkDevice)NGXContext::get().get_device(),
			p_command_buffer,
			1,
			1,
			&p_context->feature,
			parameters,
			&create_params);
}

DLSSEffect::DLSSEffect() {
	Vector<String> modes;
	modes.push_back("\n");
	shaders.mvec_decode_shader.initialize(modes, "");
	shaders.mvec_decode_version = shaders.mvec_decode_shader.version_create();
	shaders.mvec_decode_pipeline = RD::get_singleton()->compute_pipeline_create(
			shaders.mvec_decode_shader.version_get_shader(shaders.mvec_decode_version, 0));
}

DLSSEffect::~DLSSEffect() {
	shaders.mvec_decode_shader.version_free(shaders.mvec_decode_version);
}

DLSSContext *DLSSEffect::create_context(Size2i p_internal_size, Size2i p_target_size) {
	if (!NGXContext::get().is_ray_reconstruction_available()) {
		return nullptr;
	}
	return memnew(RendererRD::DLSSContextInner(p_internal_size, p_target_size));
}

void DLSSEffect::upscale(const DLSSContext::Parameters &p_params) {
	DLSSContextInner *context = (DLSSContextInner *)p_params.context;
	if (context == nullptr || !p_params.dlss_rr || !NGXContext::get().is_ray_reconstruction_available()) {
		return;
	}
	if (context->delay > 0) {
		--context->delay;
		return;
	}

	context->last_parameters = p_params;
	context->last_effect = this;

	{
		RD::get_singleton()->draw_command_begin_label("Decode Invalid Motion Vectors");
		UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
		ERR_FAIL_NULL(uniform_set_cache);
		MaterialStorage *material_storage = MaterialStorage::get_singleton();
		ERR_FAIL_NULL(material_storage);

		RD::Uniform u_velocity_image(RD::UNIFORM_TYPE_IMAGE, 0, p_params.velocity);
		RD::Uniform u_depth_texture(RD::UNIFORM_TYPE_TEXTURE, 0, p_params.depth);
		RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
		RID shader = shaders.mvec_decode_shader.version_get_shader(shaders.mvec_decode_version, 0);
		ERR_FAIL_COND(shader.is_null());

		RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, shaders.mvec_decode_pipeline);
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_velocity_image), 0);
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_depth_texture), 1);

		RD::TextureFormat texture_format = RD::get_singleton()->texture_get_format(p_params.velocity);
		float push_constants[20];
		push_constants[0] = texture_format.width;
		push_constants[1] = texture_format.height;
		push_constants[2] = 0.0f;
		push_constants[3] = 0.0f;
		memcpy(push_constants + 4, &p_params.reprojection.columns[0].x, sizeof(float) * 16);
		RD::get_singleton()->compute_list_set_push_constant(compute_list, push_constants, sizeof(push_constants));
		RD::get_singleton()->compute_list_dispatch_threads(compute_list, texture_format.width, texture_format.height, 1);
		RD::get_singleton()->compute_list_add_barrier(compute_list);
		RD::get_singleton()->compute_list_end();
		RD::get_singleton()->draw_command_end_label();
	}

	RD::CallbackResource resources[8];
	int resource_count = 0;
	resources[resource_count++] = { .rid = p_params.color, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	resources[resource_count++] = { .rid = p_params.output, .usage = RD::CALLBACK_RESOURCE_USAGE_STORAGE_IMAGE_READ_WRITE };
	resources[resource_count++] = { .rid = p_params.depth, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	resources[resource_count++] = { .rid = p_params.velocity, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	resources[resource_count++] = { .rid = p_params.dlss_rr_diffuse_albedo, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	resources[resource_count++] = { .rid = p_params.dlss_rr_specular_albedo, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	resources[resource_count++] = { .rid = p_params.dlss_rr_normal_roughness, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	resources[resource_count++] = { .rid = p_params.dlss_rr_specular_hit_dist, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE };
	RD::get_singleton()->driver_callback_add(
			(RDD::DriverCallback)DLSSEffect::_upscale_internal_graph_callback,
			p_params.context,
			VectorView<RD::CallbackResource>(resources, resource_count));
}

void DLSSEffect::_upscale_internal(RDD::CommandBufferID p_command_buffer, const DLSSContext::Parameters &p_params) {
	DLSSContextInner *context = (DLSSContextInner *)p_params.context;
	VkCommandBuffer command_buffer = (VkCommandBuffer)RD::get_singleton()->get_device_driver()->command_buffer_get_native_handle(p_command_buffer);

	if (context->feature == nullptr) {
		NVSDK_NGX_Result result = _ngx_create_ray_reconstruction(context, command_buffer, p_params.reverse_depth);
		if (NVSDK_NGX_FAILED(result)) {
			ERR_PRINT_ONCE(vformat("Failed to create NVIDIA NGX Ray Reconstruction (0x%08x).", uint64_t(uint32_t(result))));
			return;
		}
	}

	NVSDK_NGX_Resource_VK color = _ngx_resource_from_texture(p_params.color, false);
	NVSDK_NGX_Resource_VK output = _ngx_resource_from_texture(p_params.output, true);
	NVSDK_NGX_Resource_VK depth = _ngx_resource_from_texture(p_params.depth, false);
	NVSDK_NGX_Resource_VK velocity = _ngx_resource_from_texture(p_params.velocity, false);
	NVSDK_NGX_Resource_VK diffuse_albedo = _ngx_resource_from_texture(p_params.dlss_rr_diffuse_albedo, false);
	NVSDK_NGX_Resource_VK specular_albedo = _ngx_resource_from_texture(p_params.dlss_rr_specular_albedo, false);
	NVSDK_NGX_Resource_VK normal_roughness = _ngx_resource_from_texture(p_params.dlss_rr_normal_roughness, false);
	NVSDK_NGX_Resource_VK specular_hit_distance = _ngx_resource_from_texture(p_params.dlss_rr_specular_hit_dist, false);

	Projection world_to_view(p_params.cam_transform.affine_inverse());
	_ngx_matrix_from_projection(world_to_view, context->world_to_view);
	_ngx_matrix_from_projection(p_params.cam_projection, context->view_to_clip);

	NVSDK_NGX_VK_DLSSD_Eval_Params evaluate_params = {};
	evaluate_params.pInColor = &color;
	evaluate_params.pInOutput = &output;
	evaluate_params.pInDepth = &depth;
	evaluate_params.pInMotionVectors = &velocity;
	evaluate_params.pInDiffuseAlbedo = &diffuse_albedo;
	evaluate_params.pInSpecularAlbedo = &specular_albedo;
	evaluate_params.pInNormals = &normal_roughness;
	evaluate_params.pInRoughness = nullptr;
	evaluate_params.pInSpecularHitDistance = &specular_hit_distance;
	evaluate_params.pInWorldToViewMatrix = context->world_to_view;
	evaluate_params.pInViewToClipMatrix = context->view_to_clip;
	evaluate_params.InJitterOffsetX = -p_params.jitter.x;
	evaluate_params.InJitterOffsetY = -p_params.jitter.y;
	evaluate_params.InRenderSubrectDimensions = {
		(unsigned int)p_params.internal_size.x,
		(unsigned int)p_params.internal_size.y
	};
	evaluate_params.InReset = p_params.reset_accumulation ? 1 : 0;
	evaluate_params.InMVScaleX = 1.0f;
	evaluate_params.InMVScaleY = 1.0f;
	evaluate_params.InPreExposure = 1.0f;
	evaluate_params.InExposureScale = 1.0f;
	evaluate_params.InFrameTimeDeltaInMsec = p_params.delta_time * 1000.0f;

	NVSDK_NGX_Parameter *parameters = (NVSDK_NGX_Parameter *)NGXContext::get().get_capability_parameters();
	NVSDK_NGX_Result result = NGX_VULKAN_EVALUATE_DLSSD_EXT(
			command_buffer,
			context->feature,
			parameters,
			&evaluate_params);
	if (NVSDK_NGX_FAILED(result)) {
		ERR_PRINT_ONCE(vformat("NVIDIA NGX Ray Reconstruction evaluation failed (0x%08x).", uint64_t(uint32_t(result))));
	}
}

void RendererRD::DLSSEffect::_upscale_internal_graph_callback(
		RenderingDeviceDriver *p_driver,
		RDD::CommandBufferID p_command_buffer,
		void *p_userdata) {
	DLSSContextInner *self = (DLSSContextInner *)p_userdata;
	self->last_effect->_upscale_internal(p_command_buffer, self->last_parameters);
}

bool DLSSEffect::is_ready(DLSSContext *p_context) {
	DLSSContextInner *context = (DLSSContextInner *)p_context;
	return context != nullptr && context->delay == 0 && context->feature != nullptr;
}
