#include "config.h"
#include "globals.h"
#include "logger.h"
#include <string.h>
#include <wups/config.h>
#include <wups/config/WUPSConfigItemBoolean.h>
#include <wups/config_api.h>
#include <wups/storage.h>

static void bool_item_callback(ConfigItemBoolean *item, bool newValue) {
    if (!item || !item->identifier) {
        return;
    }
    if (strcmp(AUTO_APPLY_SINGLE_MODPACK_STRING, item->identifier) == 0) {
        gAutoApplySingleModpack = newValue;
    } else if (strcmp(SKIP_PREPARE_FOR_SINGLE_MODPACK_STRING, item->identifier) == 0) {
        gSkipPrepareIfSingleModpack = newValue;
    } else if (strcmp(SDCAFIINE_ENABLED_STRING, item->identifier) == 0) {
        gSDCafiineEnabled = newValue;
    } else {
        return;
    }
    WUPSStorageAPI_StoreBool(nullptr, item->identifier, newValue);
}

static WUPSConfigAPICallbackStatus ConfigMenuOpenedCallback(WUPSConfigCategoryHandle rootHandle) {
    WUPSConfigItemBoolean_AddToCategoryEx(rootHandle,
                                          SDCAFIINE_ENABLED_STRING,
                                          "启用 SDCafiine (需重启游戏)",
                                          DEFAULT_SDCAFIINE_ENABLED,
                                          gSDCafiineEnabled,
                                          &bool_item_callback,
                                          "开启",
                                          "关闭");

    WUPSConfigCategoryHandle advancedHandle = {};
    WUPSConfigAPICreateCategoryOptionsV1 advOpts = {.name = "高级设置"};
    if (WUPSConfigAPI_Category_Create(advOpts, &advancedHandle) == WUPSCONFIG_API_RESULT_SUCCESS) {
        WUPSConfigItemBoolean_AddToCategoryEx(advancedHandle,
                                              AUTO_APPLY_SINGLE_MODPACK_STRING,
                                              "仅有一个补丁包时自动加载",
                                              DEFAULT_AUTO_APPLY_SINGLE_MODPACK,
                                              gAutoApplySingleModpack,
                                              &bool_item_callback,
                                              "开启",
                                              "关闭");

        WUPSConfigItemBoolean_AddToCategoryEx(advancedHandle,
                                              SKIP_PREPARE_FOR_SINGLE_MODPACK_STRING,
                                              "跳过“正在准备补丁包”界面",
                                              DEFAULT_SKIP_PREPARE_IF_SINGLE_MODPACK,
                                              gSkipPrepareIfSingleModpack,
                                              &bool_item_callback,
                                              "开启",
                                              "关闭");

        if (WUPSConfigAPI_Category_AddCategory(rootHandle, advancedHandle) != WUPSCONFIG_API_RESULT_SUCCESS) {
            WUPSConfigAPI_Category_Destroy(advancedHandle);
        }
    }

    return WUPSCONFIG_API_CALLBACK_RESULT_SUCCESS;
}

static void ConfigMenuClosedCallback() {
    WUPSStorageAPI_SaveStorage(false);
}

static void loadOrStoreDefaultBool(const char *key, bool *target, bool defaultVal) {
    if (WUPSStorageAPI_GetBool(nullptr, key, target) != WUPS_STORAGE_ERROR_SUCCESS) {
        *target = defaultVal;
        WUPSStorageAPI_StoreBool(nullptr, key, defaultVal);
    }
}

void InitStorageAndConfig() {
    loadOrStoreDefaultBool(AUTO_APPLY_SINGLE_MODPACK_STRING, &gAutoApplySingleModpack, DEFAULT_AUTO_APPLY_SINGLE_MODPACK);
    loadOrStoreDefaultBool(SDCAFIINE_ENABLED_STRING, &gSDCafiineEnabled, DEFAULT_SDCAFIINE_ENABLED);
    loadOrStoreDefaultBool(SKIP_PREPARE_FOR_SINGLE_MODPACK_STRING, &gSkipPrepareIfSingleModpack, DEFAULT_SKIP_PREPARE_IF_SINGLE_MODPACK);
    WUPSStorageAPI_SaveStorage(false);

    WUPSConfigAPIOptionsV1 configOptions = {.name = "SDCafiine 补丁加载"};
    WUPSConfigAPI_Init(configOptions, ConfigMenuOpenedCallback, ConfigMenuClosedCallback);
}
