#include "modpackSelector.h"
#include "globals.h"
#include "utils/input.h"
#include "utils/logger.h"
#include "utils/ttf_osscreen.h"
#include "version.h"
#include <content_redirection/redirection.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memfrmheap.h>
#include <coreinit/memheap.h>
#include <coreinit/screen.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <memory/mappedmemory.h>
#include <strings.h>
#include <sys/stat.h>
#include <wups/storage.h>

enum ScreenBufAllocKind {
    BUF_NONE = 0,
    BUF_MAPPED = 1,
    BUF_MEM1 = 2,
    BUF_DEFAULT = 3,
};

static constexpr uint32_t kMem1StateTag = 0x53444346u; // "SDCF"

static constexpr uint32_t kColTitle  = 0x66DDFFFFu;
static constexpr uint32_t kColWhite  = 0xFFFFFFFFu;
static constexpr uint32_t kColHint   = 0xB8D0E0FFu;
static constexpr uint32_t kColSelect = 0xFFEE55FFu;
static constexpr uint32_t kColWarn   = 0xFFAA44FFu;
static constexpr uint32_t kColError  = 0xFF5555FFu;

static uint8_t *screenBuffer_0 = nullptr;
static uint8_t *screenBuffer_1 = nullptr;
static ScreenBufAllocKind sBufAllocKind = BUF_NONE;

static bool ScreenInit() {
    if (screenBuffer_0 != nullptr) {
        return true;
    }

    OSScreenInit();
    const uint32_t sz0 = OSScreenGetBufferSizeEx(SCREEN_TV);
    const uint32_t sz1 = OSScreenGetBufferSizeEx(SCREEN_DRC);

    // 1. Prefer MappedMemory (standard Aroma path)
    screenBuffer_0 = static_cast<uint8_t *>(MEMAllocFromMappedMemoryForGX2Ex(sz0, 0x100));
    screenBuffer_1 = static_cast<uint8_t *>(MEMAllocFromMappedMemoryForGX2Ex(sz1, 0x100));
    if (screenBuffer_0 != nullptr && screenBuffer_1 != nullptr) {
        sBufAllocKind = BUF_MAPPED;
    } else {
        if (screenBuffer_0) MEMFreeToMappedMemory(screenBuffer_0);
        if (screenBuffer_1) MEMFreeToMappedMemory(screenBuffer_1);
        screenBuffer_0 = nullptr;
        screenBuffer_1 = nullptr;

        // 2. Fallback to MEM1 FrameHeap (prevents OOM when multiple plugins shrink MappedMemory)
        MEMHeapHandle mem1 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM1);
        if (mem1 != nullptr && MEMRecordStateForFrmHeap(mem1, kMem1StateTag)) {
            screenBuffer_0 = static_cast<uint8_t *>(MEMAllocFromFrmHeapEx(mem1, sz0, 0x100));
            screenBuffer_1 = static_cast<uint8_t *>(MEMAllocFromFrmHeapEx(mem1, sz1, 0x100));
            if (screenBuffer_0 != nullptr && screenBuffer_1 != nullptr) {
                sBufAllocKind = BUF_MEM1;
            } else {
                MEMFreeByStateToFrmHeap(mem1, kMem1StateTag);
                screenBuffer_0 = nullptr;
                screenBuffer_1 = nullptr;
            }
        }

        // 3. Final fallback to DefaultHeap
        if (sBufAllocKind == BUF_NONE) {
            screenBuffer_0 = static_cast<uint8_t *>(MEMAllocFromDefaultHeapEx(sz0, 0x100));
            screenBuffer_1 = static_cast<uint8_t *>(MEMAllocFromDefaultHeapEx(sz1, 0x100));
            if (screenBuffer_0 != nullptr && screenBuffer_1 != nullptr) {
                sBufAllocKind = BUF_DEFAULT;
            } else {
                if (screenBuffer_0) MEMFreeToDefaultHeap(screenBuffer_0);
                if (screenBuffer_1) MEMFreeToDefaultHeap(screenBuffer_1);
                screenBuffer_0 = nullptr;
                screenBuffer_1 = nullptr;
                DEBUG_FUNCTION_LINE_ERR("Failed to allocate screenBuffer");
                OSFatal("SDCafiine: 无法分配屏幕缓冲内存。");
                return false;
            }
        }
    }

    OSScreenSetBufferEx(SCREEN_TV, screenBuffer_0);
    OSScreenSetBufferEx(SCREEN_DRC, screenBuffer_1);

    OSScreenEnableEx(SCREEN_TV, 1);
    OSScreenEnableEx(SCREEN_DRC, 1);

    OSScreenClearBufferEx(SCREEN_TV, 0);
    OSScreenClearBufferEx(SCREEN_DRC, 0);
    OSScreenFlipBuffersEx(SCREEN_TV);
    OSScreenFlipBuffersEx(SCREEN_DRC);

    TtfOsScreen_Init();
    return true;
}

static void ScreenDeInit() {
    if (screenBuffer_0 != nullptr) {
        OSScreenClearBufferEx(SCREEN_TV, 0);
        OSScreenClearBufferEx(SCREEN_DRC, 0);
        OSScreenFlipBuffersEx(SCREEN_TV);
        OSScreenFlipBuffersEx(SCREEN_DRC);
    }

    TtfOsScreen_Deinit();

    switch (sBufAllocKind) {
        case BUF_MAPPED:
            if (screenBuffer_0) MEMFreeToMappedMemory(screenBuffer_0);
            if (screenBuffer_1) MEMFreeToMappedMemory(screenBuffer_1);
            break;
        case BUF_MEM1: {
            MEMHeapHandle mem1 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM1);
            if (mem1 != nullptr) {
                MEMFreeByStateToFrmHeap(mem1, kMem1StateTag);
            }
            break;
        }
        case BUF_DEFAULT:
            if (screenBuffer_0) MEMFreeToDefaultHeap(screenBuffer_0);
            if (screenBuffer_1) MEMFreeToDefaultHeap(screenBuffer_1);
            break;
        default:
            break;
    }

    screenBuffer_0 = nullptr;
    screenBuffer_1 = nullptr;
    sBufAllocKind = BUF_NONE;
}

static void ClearBothScreens() {
    OSScreenClearBufferEx(SCREEN_TV, 0);
    OSScreenClearBufferEx(SCREEN_DRC, 0);
}

static void FlipBothScreens() {
    OSScreenFlipBuffersEx(SCREEN_TV);
    OSScreenFlipBuffersEx(SCREEN_DRC);
}

static int comparePackNames(const void *a, const void *b) {
    const char *sa = *static_cast<const char *const *>(a);
    const char *sb = *static_cast<const char *const *>(b);
    return strcasecmp(sa, sb);
}

static void freePackList(char **names, int count) {
    if (!names) return;
    for (int i = 0; i < count; i++) {
        free(names[i]);
    }
    free(names);
}

static char **listSubdirsSorted(const char *dirPath, int *outCount) {
    *outCount = 0;
    DIR *dir = opendir(dirPath);
    if (!dir) return nullptr;

    int cap = 8;
    int count = 0;
    char **names = static_cast<char **>(malloc(sizeof(char *) * cap));
    if (!names) {
        closedir(dir);
        return nullptr;
    }

    struct dirent *ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (!(ent->d_type & DT_DIR)) continue;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

        if (count >= cap) {
            int newCap = cap * 2;
            char **tmp = static_cast<char **>(realloc(names, sizeof(char *) * newCap));
            if (!tmp) break;
            names = tmp;
            cap = newCap;
        }
        size_t len = strlen(ent->d_name);
        char *copy = static_cast<char *>(malloc(len + 1));
        if (!copy) break;
        memcpy(copy, ent->d_name, len + 1);
        names[count++] = copy;
    }
    closedir(dir);

    if (count > 1) {
        qsort(names, static_cast<size_t>(count), sizeof(char *), comparePackNames);
    }
    *outCount = count;
    return names;
}

static bool ReplaceContentInternal(const char *basePath, const char *subdir, CRLayerHandle *layerHandle) {
    char layerName[48];
    char fullPath[512];
    snprintf(layerName, sizeof(layerName), "SDCafiine /vol/%s", subdir);
    snprintf(fullPath, sizeof(fullPath), "%s/%s", basePath, subdir);

    struct stat st {};
    if (stat(fullPath, &st) < 0) {
        return false;
    }

    const auto res = ContentRedirection_AddFSLayer(
            layerHandle,
            layerName,
            fullPath,
            strcmp(subdir, "aoc") == 0 ? FS_LAYER_TYPE_AOC_MERGE : FS_LAYER_TYPE_CONTENT_MERGE);
    if (res != CONTENT_REDIRECTION_RESULT_SUCCESS) {
        DEBUG_FUNCTION_LINE_ERR("AddFSLayer failed: %s (%d)", fullPath, res);
        return false;
    }
    return true;
}

bool ReplaceContent(const char *basePath, const char *modpack) {
    const bool contentRes = ReplaceContentInternal(basePath, "content", &gContentLayerHandle);
    const bool aocRes     = ReplaceContentInternal(basePath, "aoc", &gAocLayerHandle);

    if (!contentRes && !aocRes) {
        const bool screenWasAllocated = (screenBuffer_0 != nullptr);
        if (!ScreenInit()) {
            OSFatal("SDCafiine: 应用补丁包失败。");
        }
        uint32_t sleepTime = 3000;
        ClearBothScreens();
        TtfOsScreen_Printf(0, kColTitle, "SDCafiine 补丁加载 %s", VERSION_FULL);
        TtfOsScreen_Printf(2, kColError, "补丁包应用失败，将按原版启动游戏...");

        bool folderExists = false;
        struct stat st {};
        char subPath[512];
        snprintf(subPath, sizeof(subPath), "%s/content", basePath);
        if (stat(subPath, &st) >= 0) {
            folderExists = true;
        } else {
            TtfOsScreen_Printf(4, kColWarn, "未找到 content 目录：%s/content", modpack);
        }

        snprintf(subPath, sizeof(subPath), "%s/aoc", basePath);
        if (stat(subPath, &st) >= 0) {
            folderExists = true;
        } else {
            TtfOsScreen_Printf(5, kColWarn, "未找到 aoc 目录：%s/aoc", modpack);
        }

        if (folderExists) {
            TtfOsScreen_Printf(7, kColError, "内容重定向挂载失败 (AddFSLayer)");
        } else {
            sleepTime = 5000;
            TtfOsScreen_Printf(7, kColWarn, "补丁包内至少需要包含 content 或 aoc 目录！");

            DIR *dir = opendir(basePath);
            if (dir) {
                if (readdir(dir) != nullptr) {
                    sleepTime = 7000;
                    TtfOsScreen_Printf(9, kColWarn, "检测到旧版目录结构：");
                    TtfOsScreen_Printf(10, kColWhite, "请将补丁文件移动到补丁包的 content 子目录下。");
                }
                closedir(dir);
            }
        }

        FlipBothScreens();
        OSSleepTicks(OSMillisecondsToTicks(sleepTime));
        if (!screenWasAllocated) {
            ScreenDeInit();
        }
        return false;
    }
    return true;
}

void HandleMultiModPacks(uint64_t titleID) {
    screenBuffer_0 = nullptr;
    screenBuffer_1 = nullptr;
    sBufAllocKind = BUF_NONE;

    char titleIDString[17];
    snprintf(titleIDString, sizeof(titleIDString), "%016llX", static_cast<unsigned long long>(titleID));

    char modTitleIDPath[128];
    char modTitleIDPathOld[128];
    snprintf(modTitleIDPath, sizeof(modTitleIDPath), "fs:/vol/external01/wiiu/sdcafiine/%s", titleIDString);
    snprintf(modTitleIDPathOld, sizeof(modTitleIDPathOld), "fs:/vol/external01/sdcafiine/%s", titleIDString);

    int packCount = 0;
    char **packNames = listSubdirsSorted(modTitleIDPath, &packCount);

    if (packCount == 0) {
        freePackList(packNames, packCount);
        DIR *dir = opendir(modTitleIDPathOld);
        if (dir) {
            closedir(dir);
            if (!ScreenInit()) {
                OSFatal("SDCafiine: 请将 sd:/sdcafiine 迁移至 sd:/wiiu/sdcafiine。");
            }
            ClearBothScreens();
            TtfOsScreen_Printf(0, kColTitle, "SDCafiine 补丁加载 %s", VERSION_FULL);
            TtfOsScreen_Printf(2, kColWarn, "检测到旧版 SDCafiine 目录结构！");
            TtfOsScreen_Printf(3, kColWhite, "请将 sd:/sdcafiine 迁移到 sd:/wiiu/sdcafiine");
            TtfOsScreen_Printf(5, kColHint, "本次将以原版模式启动游戏...");
            FlipBothScreens();
            OSSleepTicks(OSMillisecondsToTicks(8000));
            ScreenDeInit();
        }
        return;
    }

    if (packCount == 1 && gAutoApplySingleModpack && gSkipPrepareIfSingleModpack) {
        char fullPackPath[512];
        snprintf(fullPackPath, sizeof(fullPackPath), "%s/%s", modTitleIDPath, packNames[0]);
        ReplaceContent(fullPackPath, packNames[0]);
        freePackList(packNames, packCount);
        return;
    }

    const bool displayAutoSkipOption = (packCount == 1);
    int selected = 0;
    int initScreen = 1;
    int wantToExit = 0;
    int page = 0;
    const int perPage = displayAutoSkipOption ? 10 : 11;
    const int maxPages = (packCount + perPage - 1) / perPage;
    int curState = (gAutoApplySingleModpack && packCount == 1) ? 1 : 0;

    const int durationInFrames = 60;
    int frameCounter = 0;

    KPADInit();
    WPADEnableURCC(true);

    if (!ScreenInit()) {
        KPADShutdown();
        freePackList(packNames, packCount);
        return;
    }

    VPADStatus vpad_data {};
    VPADReadError vpad_error = VPAD_READ_SUCCESS;
    KPADStatus kpad_data {};
    KPADError kpad_error = KPAD_ERROR_OK;

    while (true) {
        uint32_t buttonsTriggered = 0;

        VPADRead(VPAD_CHAN_0, &vpad_data, 1, &vpad_error);
        if (vpad_error == VPAD_READ_SUCCESS) {
            buttonsTriggered = vpad_data.trigger;
        }

        for (int i = 0; i < 4; i++) {
            memset(&kpad_data, 0, sizeof(kpad_data));
            if (KPADReadEx(static_cast<KPADChan>(i), &kpad_data, 1, &kpad_error) > 0) {
                if (kpad_error == KPAD_ERROR_OK && kpad_data.extensionType != 0xFF) {
                    if (kpad_data.extensionType == WPAD_EXT_CORE || kpad_data.extensionType == WPAD_EXT_NUNCHUK) {
                        buttonsTriggered |= remapWiiMoteButtons(kpad_data.trigger);
                    } else {
                        buttonsTriggered |= remapClassicButtons(kpad_data.classic.trigger);
                    }
                }
            }
        }

        if (curState == 1) {
            if (buttonsTriggered & VPAD_BUTTON_MINUS) {
                curState = 0;
                initScreen = 1;
                continue;
            }

            if (initScreen) {
                ClearBothScreens();
                TtfOsScreen_Printf(0, kColTitle, "SDCafiine 补丁加载 %s", VERSION_FULL);
                TtfOsScreen_Printf(2, kColWhite, "正在准备补丁包「%s」...", packNames[0]);
                TtfOsScreen_Printf(4, kColHint, "按 减号键 (-) 打开补丁选择菜单");
                FlipBothScreens();
                initScreen = 0;
            }

            if (frameCounter >= durationInFrames) {
                char fullPackPath[512];
                snprintf(fullPackPath, sizeof(fullPackPath), "%s/%s", modTitleIDPath, packNames[0]);
                ReplaceContent(fullPackPath, packNames[0]);
                break;
            }

            frameCounter++;
        } else {
            if (buttonsTriggered & VPAD_BUTTON_A) {
                wantToExit = 1;
                initScreen = 1;
            } else if (packCount == 1 && (buttonsTriggered & VPAD_BUTTON_MINUS)) {
                ClearBothScreens();
                TtfOsScreen_Printf(0, kColTitle, "SDCafiine 补丁加载 %s", VERSION_FULL);
                TtfOsScreen_Printf(2, kColWhite, "正在保存设置...");
                FlipBothScreens();

                gAutoApplySingleModpack = !gAutoApplySingleModpack;
                if (WUPSStorageAPI_StoreBool(nullptr, AUTO_APPLY_SINGLE_MODPACK_STRING, gAutoApplySingleModpack) == WUPS_STORAGE_ERROR_SUCCESS) {
                    WUPSStorageAPI_SaveStorage(false);
                }
                initScreen = 1;
            } else if (buttonsTriggered & VPAD_BUTTON_B) {
                break;
            } else if (buttonsTriggered & VPAD_BUTTON_DOWN) {
                selected++;
                initScreen = 1;
            } else if (buttonsTriggered & VPAD_BUTTON_UP) {
                selected--;
                initScreen = 1;
            } else if (buttonsTriggered & VPAD_BUTTON_L) {
                selected -= perPage;
                initScreen = 1;
            } else if (buttonsTriggered & VPAD_BUTTON_R) {
                selected += perPage;
                initScreen = 1;
            }

            if (selected < 0) selected = 0;
            if (selected >= packCount) selected = packCount - 1;
            page = selected / perPage;

            if (wantToExit) {
                char fullPackPath[512];
                snprintf(fullPackPath, sizeof(fullPackPath), "%s/%s", modTitleIDPath, packNames[selected]);
                ReplaceContent(fullPackPath, packNames[selected]);
                break;
            }

            if (initScreen) {
                ClearBothScreens();
                TtfOsScreen_Printf(0, kColTitle, "SDCafiine 补丁加载 %s", VERSION_FULL);
                TtfOsScreen_Printf(2, kColHint, "按 A 启动选中的补丁包  |  按 B 原版直接启动");
                int row = 3;
                if (packCount == 1) {
                    TtfOsScreen_Printf(row++, kColHint,
                                       gAutoApplySingleModpack ? "按 - 键关闭单补丁包自动启动" : "按 - 键开启单补丁包自动启动");
                }
                row++;

                const int startIdx = page * perPage;
                const int endIdx = (startIdx + perPage < packCount) ? (startIdx + perPage) : packCount;
                for (int i = startIdx; i < endIdx; i++) {
                    if (i == selected) {
                        TtfOsScreen_Printf(row++, kColSelect, "▶ %s", packNames[i]);
                    } else {
                        TtfOsScreen_Printf(row++, kColWhite, "   %s", packNames[i]);
                    }
                }

                if (maxPages > 0) {
                    TtfOsScreen_Printf(16, kColHint, "第 %02d/%02d 页  (L / R 翻页)", page + 1, maxPages);
                }

                FlipBothScreens();
                initScreen = 0;
            }
        }
    }

    ScreenDeInit();
    KPADShutdown();
    freePackList(packNames, packCount);
}
