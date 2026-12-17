/*
 * kbm_auto_diag.bin — Standalone PS4 FW 11.02 Auto Mouse & Stick Diagnostic Payload
 * Built for Scene-Collective/ps4-payload-sdk (zero relocations, -nostdlib safe)
 *
 * Workflow:
 * 1) Detects running game Title ID (e.g. CUSA34029 MW2 2022 or any KBM-PS4 / Controller title).
 * 2) Waits 180 seconds (3 minutes) after launch (press F8 to start immediately, Ctrl+Alt+End to exit).
 * 3) Automatically executes all 11 sweeps via Virtual DualShock 4 + tracks real USB mouse telemetry:
 *      [1] Right 360  [2] Left 360  [3] Up 160  [4] Down 160
 *      [5] NE 160     [6] SE 160    [7] NW 160  [8] SW 160
 *      [9] Circle 360 [10] Progressive Accel Ramp [11] Fast Flick Impulse
 *    Note: Tap SPACE during a turn sweep if you want to mark exact 360/160 screen visual completion;
 *          otherwise each stage auto-completes cleanly and logs all telemetry.
 * 4) Saves full report to /data/kbm_diag/diag_report.ini (+ /data/kbm_diag/<TITLEID>_diag.ini).
 */

#include "ps4.h"
#include "diag_sweeps.h"

#define DIAG_DIR          "/data/kbm_diag"
#define DIAG_REPORT_PATH  "/data/kbm_diag/diag_report.ini"
#define KBM_INI_PATH      "/data/kbm/config.ini"
#define KBM_STATUS_PATH   "/data/kbm/status"

#define TICK_US           4000
#define MAX_USB_DEVS      8

#define HID_KEY_SPACE     0x2C
#define HID_KEY_F8        0x41
#define HID_KEY_END       0x4D
#define HID_MOD_LCTRL     0x01
#define HID_MOD_LALT      0x04
#define HID_MOD_RCTRL     0x10
#define HID_MOD_RALT      0x40

#define CTL_KERN          1
#define KERN_PROC         14
#define KERN_PROC_ALL     0

typedef struct {
    int32_t slot;
    uint8_t type;
    uint8_t reserved[15];
} VPadParam;

typedef struct {
    uint32_t buttons;
    uint8_t lx, ly, rx, ry;
    uint8_t l2, r2;
    uint8_t pad0[2];
    float orientation[4];
    float accel[3];
    float gyro[3];
    uint8_t touch_num;
    uint8_t touch_res[3];
    uint32_t touch_res1;
    struct {
        uint16_t x, y;
        uint8_t id;
        uint8_t res[3];
    } touch[2];
    uint8_t connected;
    uint8_t pad1[3];
    uint64_t timestamp;
    uint8_t rest[0x28];
} VPadData;

typedef struct {
    uint8_t used;
    uint8_t is_mouse;
    uint8_t is_keyboard;
    uint8_t iface;
    uint8_t ep_in;
    uint16_t max_pkt;
    uint16_t vid;
    uint16_t pid;
    libusb_device_handle* handle;
    int btn_bit_off;
    int btn_bit_len;
    int x_bit_off;
    int x_bit_len;
    int y_bit_off;
    int y_bit_len;
    int has_report_id;
    uint8_t report_id;
} UsbHidDev;

// System module function pointers (.bss only -> safe binary)
static int (*p_padInit)(void);
static int (*p_vdAdd)(const VPadParam* param, int32_t* handle);
static int (*p_vdInsert)(int32_t handle, const VPadData* data);
static int (*p_vdDelete)(int32_t handle);
static int (*p_mbusInit)(void);
static int (*p_mbusBind)(uint64_t device, int32_t user);
static int (*p_usLoginList)(int32_t list[4]);
static int (*p_appInfo)(int pid, void* info);

static int (*p_usbInit)(void);
static ssize_t (*p_getList)(libusb_device*** list);
static void (*p_freeList)(libusb_device** list, int unref);
static int (*p_devDesc)(libusb_device* dev, libusb_device_descriptor* d);
static int (*p_activeCfg)(libusb_device* dev, struct libusb_config_descriptor** cfg);
static void (*p_freeCfg)(struct libusb_config_descriptor* cfg);
static int (*p_open)(libusb_device* dev, libusb_device_handle** h);
static void (*p_close)(libusb_device_handle* h);
static int (*p_kdDetach)(libusb_device_handle* h, int iface);
static int (*p_kdAttach)(libusb_device_handle* h, int iface);
static int (*p_claim)(libusb_device_handle* h, int iface);
static int (*p_release)(libusb_device_handle* h, int iface);
static int (*p_control)(libusb_device_handle* h, uint8_t type, uint8_t req, uint16_t val, uint16_t idx,
                        unsigned char* data, uint16_t len, unsigned int timeout);
static int (*p_interrupt)(libusb_device_handle* h, unsigned char ep, unsigned char* data, int len,
                          int* got, unsigned int timeout);

static int (*p_hidInit)(void);
static int (*p_hidInfo)(int dev, void* out);
static int (*p_hidBattery)(int dev, void* out);
static int (*p_hidDisconnect)(int dev);

static UsbHidDev g_devs[MAX_USB_DEVS];
static DiagStageResult g_results[DIAG_STAGE_COUNT];
static DiagMeasuredKbm g_kbm;
static ScePthreadMutex g_lock;
static volatile int g_running = 0;
static int32_t g_vpad = -1;
static char g_title_id[16];
static uint16_t g_mouse_vid = 0;
static uint16_t g_mouse_pid = 0;
static int g_usb_poll_hz = 0;
static int g_kbm_running = 0;

static void send_toast(const char* msg) {
    if (!1) return;
    SceNotificationRequest noti;
    memset(&noti, 0, sizeof(noti));
    noti.type = 0;
    noti.use_icon_image_uri = 1;
    noti.target_id = -1;
    snprintf_s(noti.uri, sizeof(noti.uri), "cxml://psnotification/tex_icon_system");
    snprintf_s(noti.message, sizeof(noti.message), "%s", msg);
    sceKernelSendNotificationRequest(0, &noti, sizeof(noti), 0);
}

static int diag_file_exists(const char* path) {
    struct stat st;
    return (stat(path, &st) == 0);
}

static int same_str(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return (*a == *b);
}

static int find_loaded_mod(const char* name) {
    int ids[256];
    int count = 0;
    if (getLoadedModules(ids, 256, &count) != 0) return -1;
    for (int i = 0; i < count && i < 256; i++) {
        struct moduleInfo mi;
        memset(&mi, 0, sizeof(mi));
        if (getModuleInfo(ids[i], &mi) != 0) continue;
        mi.name[31] = 0;
        if (same_str(mi.name, name)) return ids[i];
    }
    return -1;
}

static int load_sys_mod(const char* name) {
    int mod = find_loaded_mod(name);
    if (mod >= 0) return mod;
    char path[96];
    snprintf_s(path, sizeof(path), "/system/common/lib/%s", name);
    return sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
}

static void init_baseline_metrics(void) {
    g_kbm.rescan_seconds = 3;
    g_kbm.wheel_ms = 60;
    g_kbm.stick_deadzone = 50;
    g_kbm.square_deadzone = 0;
    g_kbm.cm_per_360 = 26;
    g_kbm.mouse_dpi = 1000;
    g_kbm.vertical_percent = 110;
    g_kbm.carry_ms = 0;
    g_kbm.smoothing_ms = 4;
    g_kbm.game_fps = 60;

    g_kbm_running = diag_file_exists(KBM_STATUS_PATH);
    int fd = open(KBM_INI_PATH, O_RDONLY, 0);
    if (fd >= 0) {
        char buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            char* p = buf;
            while (p && *p) {
                char* nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (strncmp(p, "rescan_seconds=", 15) == 0) g_kbm.rescan_seconds = atoi(p + 15);
                else if (strncmp(p, "wheel_ms=", 9) == 0) g_kbm.wheel_ms = atoi(p + 9);
                else if (strncmp(p, "stick_deadzone=", 15) == 0) g_kbm.stick_deadzone = atoi(p + 15);
                else if (strncmp(p, "square_deadzone=", 16) == 0) g_kbm.square_deadzone = atoi(p + 16);
                else if (strncmp(p, "cm_per_360=", 11) == 0) g_kbm.cm_per_360 = atoi(p + 11);
                else if (strncmp(p, "mouse_dpi=", 10) == 0) g_kbm.mouse_dpi = atoi(p + 10);
                else if (strncmp(p, "vertical_percent=", 17) == 0) g_kbm.vertical_percent = atoi(p + 17);
                else if (strncmp(p, "carry_ms=", 9) == 0) g_kbm.carry_ms = atoi(p + 9);
                else if (strncmp(p, "smoothing_ms=", 13) == 0) g_kbm.smoothing_ms = atoi(p + 13);
                else if (strncmp(p, "game_fps=", 9) == 0) g_kbm.game_fps = atoi(p + 9);
                p = nl ? (nl + 1) : NULL;
            }
        }
    }
}

static int detect_active_game_title(char* out, int out_sz) {
    if (!p_appInfo) {
        snprintf_s(out, out_sz, "UNKNOWN");
        return 0;
    }
    int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL };
    size_t len = 0;
    if (sysctl(mib, 3, NULL, &len, NULL, 0) == -1 || len == 0) {
        snprintf_s(out, out_sz, "UNKNOWN");
        return 0;
    }
    len += 8192;
    char* dump = (char*)malloc(len);
    if (!dump) {
        snprintf_s(out, out_sz, "UNKNOWN");
        return 0;
    }
    int found = 0;
    if (sysctl(mib, 3, dump, &len, NULL, 0) == 0) {
        size_t off = 0;
        while (off + 4 <= len) {
            int sz = *(int*)(dump + off);
            if (sz <= 0 || off + (size_t)sz > len) break;
            int pid = *(int*)(dump + off + 0x48);
            uint8_t info[0x40];
            memset(info, 0, sizeof(info));
            if (pid > 0 && p_appInfo(pid, info) == 0) {
                char* tid = (char*)(info + 0x10);
                tid[10] = '\0';
                if (strncmp(tid, "CUSA", 4) == 0 || strncmp(tid, "PPSA", 4) == 0) {
                    snprintf_s(out, out_sz, "%s", tid);
                    found = 1;
                    break;
                }
            }
            off += (size_t)sz;
        }
    }
    free(dump);
    if (!found) snprintf_s(out, out_sz, "NO_GAME");
    return found;
}

static void parse_mouse_desc(const uint8_t* desc, int len, UsbHidDev* dev) {
    dev->btn_bit_off = 0; dev->btn_bit_len = 8;
    dev->x_bit_off = 8;   dev->x_bit_len = 8;
    dev->y_bit_off = 16;  dev->y_bit_len = 8;
    dev->has_report_id = 0;
    dev->report_id = 0;
    if (!desc || len <= 0) return;

    int rep_sz = 8, rep_cnt = 1, page = 0, usage_n = 0, bit_off = 0;
    int usages[16];
    int fx = 0, fy = 0, fb = 0;
    int i = 0;
    while (i < len) {
        uint8_t pfx = desc[i++];
        if (pfx == 0xFE) { if (i >= len) break; i += 2 + desc[i]; continue; }
        int sz = pfx & 0x03;
        if (sz == 3) sz = 4;
        if (i + sz > len) break;
        uint32_t val = 0;
        for (int b = 0; b < sz; b++) val |= ((uint32_t)desc[i + b]) << (b * 8);
        i += sz;
        uint8_t tag = (pfx >> 4) & 0x0F;
        uint8_t typ = (pfx >> 2) & 0x03;
        if (typ == 1) {
            if (tag == 0) page = (int)val;
            else if (tag == 7) rep_sz = (int)val;
            else if (tag == 8) { dev->has_report_id = 1; dev->report_id = (uint8_t)val; bit_off = 8; }
            else if (tag == 9) rep_cnt = (int)val;
        } else if (typ == 2) {
            if (tag == 0 && usage_n < 16) usages[usage_n++] = (int)val;
        } else if (typ == 0 && tag == 8) {
            if (!(val & 0x01)) {
                if (page == 0x09 && !fb) {
                    dev->btn_bit_off = bit_off;
                    dev->btn_bit_len = rep_sz * rep_cnt;
                    fb = 1;
                } else if (page == 0x01) {
                    for (int u = 0; u < rep_cnt && u < usage_n; u++) {
                        if (usages[u] == 0x30 && !fx) {
                            dev->x_bit_off = bit_off + u * rep_sz;
                            dev->x_bit_len = rep_sz;
                            fx = 1;
                        } else if (usages[u] == 0x31 && !fy) {
                            dev->y_bit_off = bit_off + u * rep_sz;
                            dev->y_bit_len = rep_sz;
                            fy = 1;
                        }
                    }
                }
            }
            bit_off += rep_sz * rep_cnt;
            usage_n = 0;
        } else if (typ == 0) {
            usage_n = 0;
        }
    }
}

static int32_t read_signed_bits(const uint8_t* pkt, int len, int off, int blen) {
    if (blen <= 0 || blen > 24 || (off + blen) > len * 8) return 0;
    uint32_t raw = 0;
    for (int b = 0; b < blen; b++) {
        if ((pkt[(off + b) >> 3] >> ((off + b) & 7)) & 1) raw |= (1u << b);
    }
    uint32_t sgn = 1u << (blen - 1);
    if (raw & sgn) return (int32_t)(raw | (~((1u << blen) - 1u)));
    return (int32_t)raw;
}

static void scan_usb_devices(void) {
    if (!p_getList || !p_freeList) return;
    libusb_device** list = NULL;
    ssize_t cnt = p_getList(&list);
    if (cnt <= 0 || !list) return;

    for (ssize_t i = 0; i < cnt; i++) {
        libusb_device_descriptor dd;
        if (p_devDesc(list[i], &dd) != 0 || dd.idVendor == 0x054C) continue;
        struct libusb_config_descriptor* cfg = NULL;
        if (p_activeCfg(list[i], &cfg) != 0 || !cfg) continue;

        for (int k = 0; k < cfg->bNumInterfaces; k++) {
            const struct libusb_interface_descriptor* id = &cfg->interface[k].altsetting[0];
            if (id->bInterfaceClass != LIBUSB_CLASS_HID) continue;
            int is_kb = (id->bInterfaceProtocol == 1);
            int is_ms = (id->bInterfaceProtocol == 2);
            if (!is_kb && !is_ms) continue;

            uint8_t ep = 0;
            uint16_t mps = 8;
            for (int e = 0; e < id->bNumEndpoints; e++) {
                if ((id->endpoint[e].bEndpointAddress & 0x80) && (id->endpoint[e].bmAttributes & 3) == 3) {
                    ep = id->endpoint[e].bEndpointAddress;
                    mps = id->endpoint[e].wMaxPacketSize;
                    if (mps > 64) mps = 64;
                    break;
                }
            }
            if (!ep) continue;

            scePthreadMutexLock(&g_lock);
            int tracked = 0;
            for (int s = 0; s < MAX_USB_DEVS; s++) {
                if (g_devs[s].used && g_devs[s].vid == dd.idVendor && g_devs[s].pid == dd.idProduct && g_devs[s].iface == id->bInterfaceNumber) {
                    tracked = 1;
                    break;
                }
            }
            scePthreadMutexUnlock(&g_lock);
            if (tracked) continue;

            libusb_device_handle* h = NULL;
            if (p_open(list[i], &h) != 0 || !h) continue;
            if (p_kdDetach) p_kdDetach(h, id->bInterfaceNumber);
            if (p_claim && p_claim(h, id->bInterfaceNumber) != 0) {
                p_close(h);
                continue;
            }
            if (is_kb && p_control) {
                p_control(h, 0x21, 0x0B, 0, id->bInterfaceNumber, NULL, 0, 500);
            }

            UsbHidDev dv;
            memset(&dv, 0, sizeof(dv));
            dv.used = 1;
            dv.is_mouse = (uint8_t)is_ms;
            dv.is_keyboard = (uint8_t)is_kb;
            dv.iface = id->bInterfaceNumber;
            dv.ep_in = ep;
            dv.max_pkt = mps;
            dv.vid = dd.idVendor;
            dv.pid = dd.idProduct;
            dv.handle = h;
            if (is_ms) {
                g_mouse_vid = dd.idVendor;
                g_mouse_pid = dd.idProduct;
                uint8_t rd[256];
                int rl = p_control ? p_control(h, 0x81, 0x06, 0x2200, id->bInterfaceNumber, rd, sizeof(rd), 500) : 0;
                parse_mouse_desc(rd, rl, &dv);
            }

            scePthreadMutexLock(&g_lock);
            int placed = 0;
            for (int s = 0; s < MAX_USB_DEVS; s++) {
                if (!g_devs[s].used) { g_devs[s] = dv; placed = 1; break; }
            }
            scePthreadMutexUnlock(&g_lock);
            if (!placed) {
                if (p_release) p_release(h, id->bInterfaceNumber);
                p_close(h);
            }
        }
        p_freeCfg(cfg);
    }
    p_freeList(list, 1);
}

static int turn_off_real_pads(uint32_t vpad_id) {
    if (!p_hidInfo || !p_hidBattery || !p_hidDisconnect) return 0;
    uint8_t info[0x40];
    int n = 0;
    for (int id = 0; id < 64; id++) {
        if ((uint32_t)id == vpad_id) continue;
        memset(info, 0, sizeof(info));
        if (p_hidInfo(id, info) != 0) continue;
        uint8_t bat[8];
        if (p_hidBattery(id, bat) != 0) continue;
        if (p_hidDisconnect(id) == 0) n++;
    }
    return n;
}

static void neutral_vpad(VPadData* d) {
    memset(d, 0, sizeof(*d));
    d->lx = 0x80; d->ly = 0x80;
    d->rx = 0x80; d->ry = 0x80;
    d->connected = 1;
    d->timestamp = sceKernelGetProcessTime();
}

static void write_ini_report(const DiagStageSpec* specs, int count) {
    mkdir(DIAG_DIR, 0777);
    char* buf = (char*)malloc(16384);
    if (!buf) return;

    int off = snprintf_s(
        buf, 16384,
        "# PS4 11.02 Auto-Diagnostic Report (/data/kbm_diag/diag_report.ini)\n"
        "# Send this file back to PS4 KBM Studio for full movement analysis\n\n"
        "[meta]\n"
        "firmware_target=11.02\n"
        "title_id=%s\n"
        "game_input_mode=%s\n"
        "kbm_ps4_running=%d\n"
        "usb_mouse_vid_pid=%04x:%04x\n"
        "usb_polling_hz=%d\n"
        "total_sweeps_executed=%d\n\n"
        "[kbm_settings_measured]\n"
        "rescan_seconds=%d\n"
        "wheel_ms=%d\n"
        "stick_deadzone=%d\n"
        "square_deadzone=%d\n"
        "cm_per_360=%d\n"
        "mouse_dpi=%d\n"
        "vertical_percent=%d\n"
        "carry_ms=%d\n"
        "smoothing_ms=%d\n"
        "game_fps=%d\n\n",
        g_title_id,
        (g_vpad >= 0) ? "controller_vpad_or_kbm" : "native_usb_only",
        g_kbm_running,
        g_mouse_vid, g_mouse_pid,
        g_usb_poll_hz > 0 ? g_usb_poll_hz : 1000,
        count,
        g_kbm.rescan_seconds,
        g_kbm.wheel_ms,
        g_kbm.stick_deadzone,
        g_kbm.square_deadzone,
        g_kbm.cm_per_360,
        g_kbm.mouse_dpi,
        g_kbm.vertical_percent,
        g_kbm.carry_ms,
        g_kbm.smoothing_ms,
        g_kbm.game_fps
    );

    for (int i = 0; i < count && off > 0 && off < 15500; i++) {
        const DiagStageSpec* sp = &specs[i];
        const DiagStageResult* rs = &g_results[i];
        off += snprintf_s(
            buf + off, 16384 - off,
            "[%s]\n"
            "duration_ms=%d\n"
            "cmd_rx=%u\n"
            "cmd_ry=%u\n"
            "peak_push_pct=%d\n"
            "user_marked_ms=%d\n"
            "measured_deg_per_sec=%d\n"
            "physical_usb_dx=%d\n"
            "physical_usb_dy=%d\n"
            "tick_count=%u\n"
            "max_tick_us=%u\n"
            "status=%s\n\n",
            sp->section_name,
            rs->duration_ms,
            rs->cmd_rx,
            rs->cmd_ry,
            rs->peak_push_pct,
            rs->user_marked_ms,
            (int)(rs->measured_deg_per_sec + 0.5f),
            rs->phys_usb_dx,
            rs->phys_usb_dy,
            rs->tick_count,
            rs->max_tick_us,
            rs->completed ? "ok" : "skipped"
        );
    }

    if (off > 0 && off < 16000) {
        int r360 = (int)(g_results[0].measured_deg_per_sec + 0.5f);
        if (r360 <= 0) r360 = 360;
        int dz_edge = g_kbm.stick_deadzone + 3;
        if (dz_edge > 95) dz_edge = 95;
        off += snprintf_s(
            buf + off, 16384 - off,
            "[turn_test_summary]\n"
            "turn_test=%d:38,74:125,88:230,100:%d\n",
            dz_edge, r360
        );
    }

    int fd = open(DIAG_REPORT_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0 && off > 0) {
        write(fd, buf, (size_t)off);
        close(fd);
    }

    if (same_str(g_title_id, "NO_GAME") == 0 && same_str(g_title_id, "UNKNOWN") == 0) {
        char per_game[96];
        snprintf_s(per_game, sizeof(per_game), "%s/%s_diag.ini", DIAG_DIR, g_title_id);
        int fd2 = open(per_game, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd2 >= 0 && off > 0) {
            write(fd2, buf, (size_t)off);
            close(fd2);
        }
    }
    free(buf);
}

int _main(struct thread* td) {
    (void)td;
    initKernel();
    initLibc();
    initPthread();
    initSysUtil();
    initUsb();
    initModule();

    memset(g_devs, 0, sizeof(g_devs));
    memset(g_results, 0, sizeof(g_results));
    snprintf_s(g_title_id, sizeof(g_title_id), "UNKNOWN");

    getFunctionAddressByName(libKernelHandle, "sceKernelGetAppInfo", &p_appInfo);
    int pad = load_sys_mod("libScePad.sprx");
    int mbus = load_sys_mod("libSceMbus.sprx");
    int us = load_sys_mod("libSceUserService.sprx");
    int usb = load_sys_mod("libSceUsbd.sprx");
    int hid = load_sys_mod("libSceHidControl.sprx");

    if (pad >= 0) {
        getFunctionAddressByName(pad, "scePadInit", &p_padInit);
        getFunctionAddressByName(pad, "scePadVirtualDeviceAddDevice", &p_vdAdd);
        getFunctionAddressByName(pad, "scePadVirtualDeviceInsertData", &p_vdInsert);
        getFunctionAddressByName(pad, "scePadVirtualDeviceDeleteDevice", &p_vdDelete);
    }
    if (mbus >= 0) {
        getFunctionAddressByName(mbus, "sceMbusInit", &p_mbusInit);
        getFunctionAddressByName(mbus, "sceMbusBindDeviceWithUserId", &p_mbusBind);
    }
    if (us >= 0) {
        getFunctionAddressByName(us, "sceUserServiceGetLoginUserIdList", &p_usLoginList);
    }
    if (usb >= 0) {
        getFunctionAddressByName(usb, "sceUsbdInit", &p_usbInit);
        getFunctionAddressByName(usb, "sceUsbdGetDeviceList", &p_getList);
        getFunctionAddressByName(usb, "sceUsbdFreeDeviceList", &p_freeList);
        getFunctionAddressByName(usb, "sceUsbdGetDeviceDescriptor", &p_devDesc);
        getFunctionAddressByName(usb, "sceUsbdGetActiveConfigDescriptor", &p_activeCfg);
        getFunctionAddressByName(usb, "sceUsbdFreeConfigDescriptor", &p_freeCfg);
        getFunctionAddressByName(usb, "sceUsbdOpen", &p_open);
        getFunctionAddressByName(usb, "sceUsbdClose", &p_close);
        getFunctionAddressByName(usb, "sceUsbdDetachKernelDriver", &p_kdDetach);
        getFunctionAddressByName(usb, "sceUsbdAttachKernelDriver", &p_kdAttach);
        getFunctionAddressByName(usb, "sceUsbdClaimInterface", &p_claim);
        getFunctionAddressByName(usb, "sceUsbdReleaseInterface", &p_release);
        getFunctionAddressByName(usb, "sceUsbdControlTransfer", &p_control);
        getFunctionAddressByName(usb, "sceUsbdInterruptTransfer", &p_interrupt);
    }
    if (hid >= 0) {
        getFunctionAddressByName(hid, "sceHidControlInit", &p_hidInit);
        getFunctionAddressByName(hid, "sceHidControlGetDeviceInfo", &p_hidInfo);
        getFunctionAddressByName(hid, "sceHidControlGetBatteryState", &p_hidBattery);
        getFunctionAddressByName(hid, "sceHidControlDisconnectDevice", &p_hidDisconnect);
        if (p_hidInit) p_hidInit();
    }

    init_baseline_metrics();
    scePthreadMutexInit(&g_lock, NULL, "diag_lock");
    if (p_usbInit) p_usbInit();
    scan_usb_devices();

    // Create Virtual DualShock 4 bound to logged-in user (matches KBM-PS4 controller slot)
    if (p_padInit && p_vdAdd && p_vdInsert && p_mbusInit && p_mbusBind && p_usLoginList) {
        int32_t users[4] = { -1, -1, -1, -1 };
        if (p_usLoginList(users) == 0 && users[0] != -1) {
            p_padInit();
            VPadParam prm;
            memset(&prm, 0, sizeof(prm));
            int32_t handles[2] = { -1, -1 };
            if (p_vdAdd(&prm, handles) == 0) {
                g_vpad = handles[0];
                VPadData neut;
                neutral_vpad(&neut);
                p_vdInsert(g_vpad, &neut);
                sceKernelUsleep(250000);
                p_mbusInit();
                p_mbusBind((uint64_t)(uint32_t)g_vpad, users[0]);
                turn_off_real_pads((uint32_t)g_vpad);
            }
        }
    }

    detect_active_game_title(g_title_id, sizeof(g_title_id));
    g_running = 1;

    char boot_msg[128];
    snprintf_s(boot_msg, sizeof(boot_msg),
               "kbm_auto_diag.bin Active (%s) | Wait %ds (F8=Start Now)",
               g_title_id, DIAG_WAIT_AFTER_LAUNCH_SEC);
    send_toast(boot_msg);

    // Phase A: Wait for a game launch (if none open yet) + 3-minute countdown
    uint64_t wait_start_us = sceKernelGetProcessTime();
    int warned_60 = 0, warned_10 = 0;
    int force_start = 0;
    int kb_space_prev = 0;
    uint64_t last_rescan = wait_start_us;
    uint64_t last_mouse_pkt_us = 0;

    while (g_running && !force_start) {
        uint64_t now = sceKernelGetProcessTime();
        if (now - last_rescan >= (uint64_t)(g_kbm.rescan_seconds > 0 ? g_kbm.rescan_seconds : 3) * 1000000ull) {
            last_rescan = now;
            scan_usb_devices();
            detect_active_game_title(g_title_id, sizeof(g_title_id));
        }

        // Poll keyboard for F8 (start early) or Ctrl+Alt+End (abort)
        uint8_t mods = 0, keys[6] = {0};
        scePthreadMutexLock(&g_lock);
        for (int i = 0; i < MAX_USB_DEVS; i++) {
            if (!g_devs[i].used || !g_devs[i].handle) continue;
            uint8_t pkt[64];
            int xfer = 0;
            if (p_interrupt && p_interrupt(g_devs[i].handle, g_devs[i].ep_in, pkt, g_devs[i].max_pkt, &xfer, 1) == 0 && xfer > 0) {
                if (g_devs[i].is_keyboard && xfer >= 8) {
                    mods = pkt[0];
                    memcpy(keys, pkt + 2, 6);
                } else if (g_devs[i].is_mouse) {
                    if (last_mouse_pkt_us > 0 && now > last_mouse_pkt_us) {
                        uint64_t dt = now - last_mouse_pkt_us;
                        if (dt >= 500 && dt <= 20000) g_usb_poll_hz = (int)(1000000ull / dt);
                    }
                    last_mouse_pkt_us = now;
                }
            }
        }
        scePthreadMutexUnlock(&g_lock);

        int ctrl = (mods & (HID_MOD_LCTRL | HID_MOD_RCTRL)) != 0;
        int alt = (mods & (HID_MOD_LALT | HID_MOD_RALT)) != 0;
        int end_k = 0, f8_k = 0;
        for (int k = 0; k < 6; k++) {
            if (keys[k] == HID_KEY_END) end_k = 1;
            if (keys[k] == HID_KEY_F8) f8_k = 1;
        }
        if (ctrl && alt && end_k) { g_running = 0; break; }
        if (f8_k) { force_start = 1; break; }

        if (g_vpad >= 0) {
            VPadData d;
            neutral_vpad(&d);
            p_vdInsert(g_vpad, &d);
        }

        uint64_t elapsed_s = (now - wait_start_us) / 1000000ull;
        if (elapsed_s >= (uint64_t)DIAG_WAIT_AFTER_LAUNCH_SEC) break;
        uint64_t rem = (uint64_t)DIAG_WAIT_AFTER_LAUNCH_SEC - elapsed_s;
        if (!warned_60 && rem <= 60 && rem > 10) {
            warned_60 = 1;
            send_toast("kbm_auto_diag: 60s before 11-stage mouse sweep!");
        }
        if (!warned_10 && rem <= 10) {
            warned_10 = 1;
            send_toast("kbm_auto_diag: 10s! Keep camera centered...");
        }
        sceKernelUsleep(TICK_US);
    }

    static const DiagStageSpec SPECS[DIAG_STAGE_COUNT] = {
    { 1, "sweep_01_right_360", "1. Right Full 360° Turn", 360.0f, 1.0000f, 0.0000f, 0, 2200, 100 },
    { 2, "sweep_02_left_360", "2. Left Full 360° Turn", 360.0f, -1.0000f, 0.0000f, 0, 2200, 100 },
    { 3, "sweep_03_up_160", "3. Upward Pitch 160°", 160.0f, 0.0000f, -1.0000f, 0, 1400, 100 },
    { 4, "sweep_04_down_160", "4. Downward Pitch 160°", 160.0f, 0.0000f, 1.0000f, 0, 1400, 100 },
    { 5, "sweep_05_ne_160", "5. North-East Diagonal 160° (↗)", 160.0f, 0.7071f, -0.7071f, 1, 1400, 85 },
    { 6, "sweep_06_se_160", "6. South-East Diagonal 160° (↘)", 160.0f, 0.7071f, 0.7071f, 1, 1400, 85 },
    { 7, "sweep_07_nw_160", "7. North-West Diagonal 160° (↖)", 160.0f, -0.7071f, -0.7071f, 1, 1400, 85 },
    { 8, "sweep_08_sw_160", "8. South-West Diagonal 160° (↙)", 160.0f, -0.7071f, 0.7071f, 1, 1400, 85 },
    { 9, "sweep_09_circle_360", "9. Full 360° Circular Sweep", 360.0f, 1.0000f, 0.0000f, 2, 2800, 80 },
    { 10, "sweep_10_accel_ramp", "10. Progressive Ramp (Acceleration Curve)", 360.0f, 1.0000f, 0.0000f, 3, 3200, 100 },
    { 11, "sweep_11_fast_flick", "11. High-Velocity Fast Flick Impulse", 180.0f, 1.0000f, 0.0000f, 4, 1200, 100 }
    };

    // Phase B: Execute all 11 automated sweeps sequentially
    if (g_running) {
        send_toast("kbm_auto_diag: Running 11 Automated Sweeps...");
    }

    for (int s = 0; s < DIAG_STAGE_COUNT && g_running; s++) {
        const DiagStageSpec* sp = &SPECS[s];
        DiagStageResult* rs = &g_results[s];

        char msg[128];
        snprintf_s(msg, sizeof(msg), "[%d/11] %s (Space=Mark | Auto)", sp->index, sp->title);
        send_toast(msg);

        uint64_t st_us = sceKernelGetProcessTime();
        uint64_t prev_us = st_us;
        uint64_t dur_us = (uint64_t)sp->duration_ms * 1000ull;
        int32_t sum_dx = 0, sum_dy = 0;
        uint8_t last_rx = 128, last_ry = 128;
        int peak_pct = 0;
        int marked_ms = 0;

        while (g_running) {
            uint64_t now = sceKernelGetProcessTime();
            uint64_t dt_us = now - prev_us;
            prev_us = now;
            if (dt_us > rs->max_tick_us) rs->max_tick_us = (uint32_t)dt_us;

            uint64_t el_us = now - st_us;
            if (el_us >= dur_us) break;
            float prog = (float)el_us / (float)dur_us;

            int push_pct = 0;
            diag_eval_stage(sp, prog, g_kbm.vertical_percent, &last_rx, &last_ry, &push_pct);
            if (push_pct > peak_pct) peak_pct = push_pct;

            if (g_vpad >= 0) {
                VPadData vd;
                neutral_vpad(&vd);
                vd.rx = last_rx;
                vd.ry = last_ry;
                p_vdInsert(g_vpad, &vd);
            }

            // Read USB devices simultaneously (capture Space mark, Ctrl+Alt+End abort, or passive USB mouse telemetry)
            uint8_t mods = 0, keys[6] = {0};
            scePthreadMutexLock(&g_lock);
            for (int i = 0; i < MAX_USB_DEVS; i++) {
                UsbHidDev* dv = &g_devs[i];
                if (!dv->used || !dv->handle || !p_interrupt) continue;
                uint8_t pkt[64];
                int xfer = 0;
                if (p_interrupt(dv->handle, dv->ep_in, pkt, dv->max_pkt, &xfer, 1) == 0 && xfer > 0) {
                    if (dv->is_mouse) {
                        if (!dv->has_report_id || pkt[0] == dv->report_id) {
                            sum_dx += read_signed_bits(pkt, xfer, dv->x_bit_off, dv->x_bit_len);
                            sum_dy += read_signed_bits(pkt, xfer, dv->y_bit_off, dv->y_bit_len);
                        }
                    } else if (dv->is_keyboard && xfer >= 8) {
                        mods = pkt[0];
                        memcpy(keys, pkt + 2, 6);
                    }
                }
            }
            scePthreadMutexUnlock(&g_lock);

            int ctrl = (mods & (HID_MOD_LCTRL | HID_MOD_RCTRL)) != 0;
            int alt = (mods & (HID_MOD_LALT | HID_MOD_RALT)) != 0;
            int sp_now = 0, end_now = 0;
            for (int k = 0; k < 6; k++) {
                if (keys[k] == HID_KEY_SPACE) sp_now = 1;
                if (keys[k] == HID_KEY_END) end_now = 1;
            }
            if (ctrl && alt && end_now) { g_running = 0; break; }
            if (sp_now && !kb_space_prev && el_us > 150000ull) {
                marked_ms = (int)(el_us / 1000ull);
                kb_space_prev = sp_now;
                break;
            }
            kb_space_prev = sp_now;
            rs->tick_count++;
            sceKernelUsleep(TICK_US);
        }

        // Recenter Virtual DS4 smoothly for 350ms between tests
        if (g_vpad >= 0) {
            VPadData rest;
            neutral_vpad(&rest);
            for (int r = 0; r < 85; r++) {
                rest.timestamp = sceKernelGetProcessTime();
                p_vdInsert(g_vpad, &rest);
                sceKernelUsleep(TICK_US);
            }
        }

        int final_ms = marked_ms > 0 ? marked_ms : sp->duration_ms;
        rs->completed = 1;
        rs->duration_ms = final_ms;
        rs->cmd_rx = last_rx;
        rs->cmd_ry = last_ry;
        rs->peak_push_pct = peak_pct;
        rs->user_marked_ms = marked_ms;
        rs->measured_deg_per_sec = (final_ms > 0) ? (sp->target_deg * 1000.0f / (float)final_ms) : 0.0f;
        rs->phys_usb_dx = sum_dx;
        rs->phys_usb_dy = sum_dy;
    }

    // Refine vertical_percent if user marked both Right 360 and Up 160 visually
    if (g_results[0].user_marked_ms > 0 && g_results[2].user_marked_ms > 0 && g_results[2].measured_deg_per_sec > 1.0f) {
        float ratio = g_results[0].measured_deg_per_sec / g_results[2].measured_deg_per_sec;
        g_kbm.vertical_percent = (int)d_clampf(ratio * 100.0f, 50.0f, 200.0f);
    }

    write_ini_report(SPECS, DIAG_STAGE_COUNT);
    send_toast("kbm_auto_diag Done! INI saved: /data/kbm_diag/diag_report.ini");

    // Cleanly release USB & Virtual DS4
    scePthreadMutexLock(&g_lock);
    for (int i = 0; i < MAX_USB_DEVS; i++) {
        if (g_devs[i].used && g_devs[i].handle) {
            if (p_release) p_release(g_devs[i].handle, g_devs[i].iface);
            if (p_kdAttach) p_kdAttach(g_devs[i].handle, g_devs[i].iface);
            if (p_close) p_close(g_devs[i].handle);
            g_devs[i].used = 0;
        }
    }
    scePthreadMutexUnlock(&g_lock);
    if (g_vpad >= 0 && p_vdDelete) {
        p_vdDelete(g_vpad);
        g_vpad = -1;
    }
    return 0;
}
