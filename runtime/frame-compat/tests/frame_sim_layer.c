// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Feline Reintgen
//
// Test-only API layer XR_APILAYER_AXRB_test_frame_sim. Placed between
// XR_APILAYER_AXRB_frame_compat and Monado, it makes Monado behave like the
// Steam Frame's SteamVR runtime as documented in docs/steam_frame.md:
//  - instances with apiVersion >= 1.1 fail with XR_ERROR_API_VERSION_UNSUPPORTED
//  - xrGetInstanceProcAddr("xrLocateSpaces") fails on 1.0 instances
//  - Meta Touch Plus/Pro profiles and grip_surface paths fail with
//    XR_ERROR_PATH_UNSUPPORTED (profiles accepted if FRAME_SIM_ALLOW_PROFILES is set)
//  - xrRequestDisplayRefreshRateFB fails with
//    XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB for any rate but the current one
//  - xrEnumerateInstanceExtensionProperties(XR_NULL_HANDLE) reports the list in
//    FRAME_SIM_EXTENSIONS (comma separated); an instance enabling an extension
//    from FRAME_SIM_REFUSE_EXTENSIONS fails with XR_ERROR_EXTENSION_NOT_PRESENT;
//    extensions in FRAME_SIM_FAKE_EXTENSIONS are accepted but not passed on.
// Single instance only (test code).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#define SIM_LAYER_NAME "XR_APILAYER_AXRB_test_frame_sim"

static PFN_xrGetInstanceProcAddr g_next_gipa;
static XrInstance g_instance;
static PFN_xrSuggestInteractionProfileBindings g_next_suggest;
static PFN_xrPathToString g_path_to_string;
static PFN_xrRequestDisplayRefreshRateFB g_next_request_rate;
static PFN_xrGetDisplayRefreshRateFB g_get_rate;

static void sim_log(const char *msg, const char *arg) { fprintf(stderr, "[frame-sim] %s%s\n", msg, arg ? arg : ""); }

static int in_list(const char *env, const char *name) {
    const char *list = getenv(env);
    if (list == NULL) {
        return 0;
    }
    const size_t n = strlen(name);
    for (const char *p = list; *p;) {
        const char *end = strchr(p, ',');
        const size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == n && strncmp(p, name, n) == 0) {
            return 1;
        }
        if (!end) {
            break;
        }
        p = end + 1;
    }
    return 0;
}

static XRAPI_ATTR XrResult XRAPI_CALL sim_enumerate_extensions(const char *layerName, uint32_t capacity, uint32_t *count,
                                                               XrExtensionProperties *props) {
    const char *list = getenv("FRAME_SIM_EXTENSIONS");
    uint32_t n = 0;
    if (list != NULL && *list) {
        for (const char *p = list;; ++n) {
            const char *end = strchr(p, ',');
            if (capacity > 0 && n < capacity) {
                const size_t len = end ? (size_t)(end - p) : strlen(p);
                memset(props[n].extensionName, 0, sizeof(props[n].extensionName));
                memcpy(props[n].extensionName, p, len < XR_MAX_EXTENSION_NAME_SIZE - 1 ? len : XR_MAX_EXTENSION_NAME_SIZE - 1);
                props[n].extensionVersion = 1;
            }
            if (!end) {
                ++n;
                break;
            }
            p = end + 1;
        }
    }
    *count = n;
    if (capacity > 0 && capacity < n) {
        return XR_ERROR_SIZE_INSUFFICIENT;
    }
    return XR_SUCCESS;
}

static XRAPI_ATTR XrResult XRAPI_CALL sim_suggest(XrInstance instance, const XrInteractionProfileSuggestedBinding *s) {
    char path[XR_MAX_PATH_LENGTH];
    uint32_t n = 0;
    if (s != NULL && getenv("FRAME_SIM_ALLOW_PROFILES") == NULL &&
        XR_SUCCEEDED(g_path_to_string(instance, s->interactionProfile, sizeof(path), &n, path)) &&
        (strstr(path, "/meta/touch_plus_controller") || strstr(path, "/meta/touch_pro_controller") ||
         strstr(path, "/facebook/touch_controller_pro"))) {
        sim_log("refusing profile ", path);
        return XR_ERROR_PATH_UNSUPPORTED;
    }
    for (uint32_t i = 0; s != NULL && i < s->countSuggestedBindings; ++i) {
        if (XR_SUCCEEDED(g_path_to_string(instance, s->suggestedBindings[i].binding, sizeof(path), &n, path)) &&
            strstr(path, "/input/grip_surface")) {
            sim_log("refusing binding ", path);
            return XR_ERROR_PATH_UNSUPPORTED;
        }
        if (strstr(path, "/input/palm_ext")) {
            sim_log("got binding ", path);
        }
    }
    return g_next_suggest(instance, s);
}

static XRAPI_ATTR XrResult XRAPI_CALL sim_request_rate(XrSession session, float rate) {
    float current = 0.0f;
    if (g_get_rate != NULL && XR_SUCCEEDED(g_get_rate(session, &current)) && rate != 0.0f &&
        (rate < current - 0.01f || rate > current + 0.01f)) {
        sim_log("refusing refresh rate change", NULL);
        return XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
    }
    return g_next_request_rate(session, rate);
}

static XRAPI_ATTR XrResult XRAPI_CALL sim_gipa(XrInstance instance, const char *name, PFN_xrVoidFunction *fn);

static XRAPI_ATTR XrResult XRAPI_CALL sim_create(const XrInstanceCreateInfo *info, const XrApiLayerCreateInfo *layerInfo,
                                                 XrInstance *instance) {
    if (strcmp(layerInfo->nextInfo->layerName, SIM_LAYER_NAME) != 0) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (XR_VERSION_MAJOR(info->applicationInfo.apiVersion) != 1 || XR_VERSION_MINOR(info->applicationInfo.apiVersion) > 0) {
        sim_log("refusing apiVersion >= 1.1", NULL);
        return XR_ERROR_API_VERSION_UNSUPPORTED;
    }
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        if (in_list("FRAME_SIM_REFUSE_EXTENSIONS", info->enabledExtensionNames[i])) {
            sim_log("refusing extension ", info->enabledExtensionNames[i]);
            return XR_ERROR_EXTENSION_NOT_PRESENT;
        }
    }
    g_next_gipa = layerInfo->nextInfo->nextGetInstanceProcAddr;
    XrApiLayerCreateInfo next = *layerInfo;
    next.nextInfo = layerInfo->nextInfo->next;
    // Extensions in FRAME_SIM_FAKE_EXTENSIONS are accepted but not passed on.
    const char *names[64];
    XrInstanceCreateInfo filtered = *info;
    filtered.enabledExtensionCount = 0;
    filtered.enabledExtensionNames = names;
    for (uint32_t i = 0; i < info->enabledExtensionCount && i < 64; ++i) {
        if (in_list("FRAME_SIM_FAKE_EXTENSIONS", info->enabledExtensionNames[i])) {
            sim_log("accepting (not forwarding) extension ", info->enabledExtensionNames[i]);
        } else {
            names[filtered.enabledExtensionCount++] = info->enabledExtensionNames[i];
        }
    }
    XrResult r = layerInfo->nextInfo->nextCreateApiLayerInstance(&filtered, &next, instance);
    if (XR_SUCCEEDED(r)) {
        g_instance = *instance;
        g_next_gipa(*instance, "xrSuggestInteractionProfileBindings", (PFN_xrVoidFunction *)&g_next_suggest);
        g_next_gipa(*instance, "xrPathToString", (PFN_xrVoidFunction *)&g_path_to_string);
        if (XR_FAILED(g_next_gipa(*instance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction *)&g_next_request_rate))) {
            g_next_request_rate = NULL;
        }
        if (XR_FAILED(g_next_gipa(*instance, "xrGetDisplayRefreshRateFB", (PFN_xrVoidFunction *)&g_get_rate))) {
            g_get_rate = NULL;
        }
        for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
            sim_log("instance extension: ", info->enabledExtensionNames[i]);
        }
    }
    return r;
}

static XRAPI_ATTR XrResult XRAPI_CALL sim_gipa(XrInstance instance, const char *name, PFN_xrVoidFunction *fn) {
    if (strcmp(name, "xrGetInstanceProcAddr") == 0) {
        *fn = (PFN_xrVoidFunction)sim_gipa;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrCreateApiLayerInstance") == 0) {
        *fn = (PFN_xrVoidFunction)sim_create;
        return XR_SUCCESS;
    }
    if (instance == XR_NULL_HANDLE) {
        if (strcmp(name, "xrEnumerateInstanceExtensionProperties") == 0) {
            *fn = (PFN_xrVoidFunction)sim_enumerate_extensions;
            return XR_SUCCESS;
        }
        *fn = NULL;
        return XR_ERROR_FUNCTION_UNSUPPORTED;
    }
    if (strcmp(name, "xrLocateSpaces") == 0) {
        *fn = NULL;
        return XR_ERROR_FUNCTION_UNSUPPORTED; // 1.0 runtime
    }
    XrResult r = g_next_gipa(instance, name, fn);
    if (XR_SUCCEEDED(r) && strcmp(name, "xrSuggestInteractionProfileBindings") == 0) {
        *fn = (PFN_xrVoidFunction)sim_suggest;
    } else if (XR_SUCCEEDED(r) && strcmp(name, "xrRequestDisplayRefreshRateFB") == 0) {
        *fn = (PFN_xrVoidFunction)sim_request_rate;
    }
    return r;
}

__attribute__((visibility("default"))) XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(
    const XrNegotiateLoaderInfo *loaderInfo, const char *layerName, XrNegotiateApiLayerRequest *req) {
    (void)loaderInfo;
    if (layerName != NULL && strcmp(layerName, SIM_LAYER_NAME) != 0) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    req->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    req->layerApiVersion = XR_MAKE_VERSION(1, 0, 34);
    req->getInstanceProcAddr = sim_gipa;
    req->createApiLayerInstance = sim_create;
    return XR_SUCCESS;
}
