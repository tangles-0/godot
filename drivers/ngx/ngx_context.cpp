/**************************************************************************/
/*  ngx_context.cpp                                                       */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "ngx_context.h"

#include "core/io/dir_access.h"
#include "core/os/os.h"
#include "core/string/print_string.h"

// Vulkan types must be declared before the NGX Vulkan headers.
// clang-format off
#include <volk.h>
#include <nvsdk_ngx_defs_dlssd.h>
#include <nvsdk_ngx_vk.h>
// clang-format on

// The SDK declarations and binaries included by ngx_sdk_path are distributed
// under NVIDIA's RTX SDK license, not Godot's MIT license.

NGXContext &NGXContext::get() {
	static NGXContext context;
	return context;
}

bool NGXContext::get_required_vulkan_extensions(Vector<CharString> &r_instance_extensions, Vector<CharString> &r_device_extensions) {
	r_instance_extensions.clear();
	r_device_extensions.clear();

	unsigned int instance_count = 0;
	unsigned int device_count = 0;
	const char **instance_extensions = nullptr;
	const char **device_extensions = nullptr;
	NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_RequiredExtensions(
			&instance_count, &instance_extensions, &device_count, &device_extensions);
	if (NVSDK_NGX_FAILED(result)) {
		WARN_PRINT(vformat("NVIDIA NGX failed to report Vulkan extensions (0x%08x).", int64_t(result)));
		return false;
	}

	for (unsigned int i = 0; i < instance_count; i++) {
		r_instance_extensions.push_back(CharString(instance_extensions[i]));
	}
	for (unsigned int i = 0; i < device_count; i++) {
		r_device_extensions.push_back(CharString(device_extensions[i]));
	}
	return true;
}

Error NGXContext::initialize_vulkan(void *p_instance, void *p_physical_device, void *p_device) {
	if (initialized) {
		return OK;
	}

	const String cache_path = OS::get_singleton()->get_cache_path().path_join("ngx");
	DirAccess::make_dir_recursive_absolute(cache_path);
	Vector<wchar_t> wide_cache_path;
	wide_cache_path.resize(cache_path.length() + 1);
	for (int i = 0; i < cache_path.length(); i++) {
		wide_cache_path.write[i] = wchar_t(cache_path[i]);
	}
	wide_cache_path.write[cache_path.length()] = 0;

	const String feature_path = OS::get_singleton()->get_executable_path().get_base_dir();
	Vector<wchar_t> wide_feature_path;
	wide_feature_path.resize(feature_path.length() + 1);
	for (int i = 0; i < feature_path.length(); i++) {
		wide_feature_path.write[i] = wchar_t(feature_path[i]);
	}
	wide_feature_path.write[feature_path.length()] = 0;
	const wchar_t *feature_paths[] = { wide_feature_path.ptr() };
	NVSDK_NGX_FeatureCommonInfo feature_info = {};
	feature_info.PathListInfo.Path = feature_paths;
	feature_info.PathListInfo.Length = 1;

	NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
			"d6fb581f-4314-4fc2-a01c-f6e9a0d59e41",
			NVSDK_NGX_ENGINE_TYPE_CUSTOM,
			"Godot NVIDIA RTX fork",
			wide_cache_path.ptr(),
			(VkInstance)p_instance,
			(VkPhysicalDevice)p_physical_device,
			(VkDevice)p_device,
			nullptr,
			nullptr,
			&feature_info);
	if (NVSDK_NGX_FAILED(result)) {
		WARN_PRINT(vformat("NVIDIA NGX Vulkan initialization failed (0x%08x).", int64_t(result)));
		return ERR_CANT_CREATE;
	}

	NVSDK_NGX_Parameter *parameters = nullptr;
	result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&parameters);
	if (NVSDK_NGX_FAILED(result) || parameters == nullptr) {
		WARN_PRINT(vformat("NVIDIA NGX capability query failed (0x%08x).", int64_t(result)));
		NVSDK_NGX_VULKAN_Shutdown1((VkDevice)p_device);
		return ERR_CANT_CREATE;
	}

	int dlss_supported = 0;
	int ray_reconstruction_supported = 0;
	int dlss_needs_driver_update = 0;
	int ray_reconstruction_needs_driver_update = 0;
	unsigned int dlss_min_driver_major = 0;
	unsigned int dlss_min_driver_minor = 0;
	unsigned int ray_reconstruction_min_driver_major = 0;
	unsigned int ray_reconstruction_min_driver_minor = 0;
	int dlss_feature_result = NVSDK_NGX_Result_Fail;
	int ray_reconstruction_feature_result = NVSDK_NGX_Result_Fail;
	NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &dlss_supported);
	NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &ray_reconstruction_supported);
	NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &dlss_needs_driver_update);
	NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &ray_reconstruction_needs_driver_update);
	NVSDK_NGX_Parameter_GetUI(parameters, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &dlss_min_driver_major);
	NVSDK_NGX_Parameter_GetUI(parameters, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &dlss_min_driver_minor);
	NVSDK_NGX_Parameter_GetUI(parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &ray_reconstruction_min_driver_major);
	NVSDK_NGX_Parameter_GetUI(parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &ray_reconstruction_min_driver_minor);
	NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &dlss_feature_result);
	NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &ray_reconstruction_feature_result);

	device = p_device;
	capability_parameters = parameters;
	initialized = true;
	dlss_available = dlss_supported != 0;
	ray_reconstruction_available = ray_reconstruction_supported != 0;

	print_line(vformat("NVIDIA NGX initialized: DLSS=%s Ray Reconstruction=%s",
			dlss_available ? "available" : "unavailable",
			ray_reconstruction_available ? "available" : "unavailable"));
	if (!dlss_available) {
		print_verbose(vformat("NVIDIA NGX DLSS status: result=0x%08x driver_update=%s minimum_driver=%d.%d",
				dlss_feature_result, dlss_needs_driver_update != 0 ? "yes" : "no",
				dlss_min_driver_major, dlss_min_driver_minor));
	}
	if (!ray_reconstruction_available) {
		print_verbose(vformat("NVIDIA NGX Ray Reconstruction status: result=0x%08x driver_update=%s minimum_driver=%d.%d",
				ray_reconstruction_feature_result, ray_reconstruction_needs_driver_update != 0 ? "yes" : "no",
				ray_reconstruction_min_driver_major, ray_reconstruction_min_driver_minor));
	}
	return OK;
}

void NGXContext::shutdown_vulkan() {
	if (!initialized) {
		return;
	}

	if (capability_parameters != nullptr) {
		NVSDK_NGX_VULKAN_DestroyParameters((NVSDK_NGX_Parameter *)capability_parameters);
	}
	NVSDK_NGX_VULKAN_Shutdown1((VkDevice)device);

	device = nullptr;
	capability_parameters = nullptr;
	initialized = false;
	dlss_available = false;
	ray_reconstruction_available = false;
}
