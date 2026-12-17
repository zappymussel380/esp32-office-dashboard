#include <stdlib.h>
#include "mbedtls/base64.h"
#include "power.h"
#include <stdio.h>
#include <string.h>
#include "esp_console.h"
#include "esp_system.h"
#include "config.h"
#include "display.h"
#include "ui.h"
#include "net.h"


static int c_cfg(int argc, char **argv) { cfg_print(); return 0; }
static int c_set(int argc, char **argv)
{
    if (argc < 2) { printf("usage: set <key> [value]   (no value = empty)\n"); return 1; }
    /* join the rest so values with spaces (SSIDs) work */
    char val[160] = "";
    for (int i = 2; i < argc; i++) {
        if (i > 2) strlcat(val, " ", sizeof(val));
        strlcat(val, argv[i], sizeof(val));
    }
    esp_err_t e = cfg_set(argv[1], val);
    printf("%s\n", e == ESP_OK ? "OK" : esp_err_to_name(e));
    return e != ESP_OK;
}
static int c_ackclear(int argc, char **argv)
{
    power_ack_clear();
    printf("acks cleared\n");
    return 0;
}

/* pem <cert|key> begin | add <b64 chunk> | save | clear | show
 * Loads a PEM (base64 of the whole file, sent in <=200-char chunks: the console line is 256). */
static char *s_pem_b64;
static size_t s_pem_n;

static void pem_discard(void)
{
    if (s_pem_b64) { memset(s_pem_b64, 0, 4096); free(s_pem_b64); }
    s_pem_b64 = NULL;
    s_pem_n = 0;
}

static int c_pem(int argc, char **argv)
{
    const char *nk = argc >= 3 ? (!strcmp(argv[1], "cert") ? "ccert" : (!strcmp(argv[1], "key") ? "ckey" : NULL)) : NULL;
    if (!nk) { printf("usage: pem <cert|key> <begin|add B64|save|clear|show>\n"); return 1; }
    const char *op = argv[2];
    if (!strcmp(op, "begin")) { pem_discard(); s_pem_b64 = calloc(1, 4096); printf("ok\n"); return 0; }
    if (!strcmp(op, "add") && argc == 4) {
        size_t n = strlen(argv[3]);
        if (!s_pem_b64 || s_pem_n + n >= 4096) { printf("ERR: begin first / too long\n"); return 1; }
        memcpy(s_pem_b64 + s_pem_n, argv[3], n);
        s_pem_n += n;
        printf("ok %u\n", (unsigned)s_pem_n);
        return 0;
    }
    if (!strcmp(op, "save")) {
        if (!s_pem_b64) { printf("ERR: nothing pending\n"); return 1; }
        unsigned char *pem = calloc(1, 4096);
        size_t olen = 0;
        int r = mbedtls_base64_decode(pem, 4095, &olen, (const unsigned char *)s_pem_b64, s_pem_n);
        pem_discard();
        pem[olen < 4095 ? olen : 4095] = 0;
        if (r || olen < 64 || strncmp((char *)pem, "-----BEGIN", 10) || !strstr((char *)pem, "-----END")) {
            printf("ERR: not a base64 PEM (%d)\n", r);
            memset(pem, 0, 4096); free(pem);
            return 1;
        }
        pem[olen] = 0;
        esp_err_t e = cfg_pem_save(nk, (char *)pem);
        memset(pem, 0, 4096); free(pem);
        printf(e == ESP_OK ? "saved %s (%u bytes), reboot to use\n" : "ERR saving %s\n", argv[1], (unsigned)olen);
        return e == ESP_OK ? 0 : 1;
    }
    if (!strcmp(op, "clear")) { pem_discard(); printf("%s\n", cfg_pem_save(nk, NULL) == ESP_OK ? "cleared" : "ERR"); return 0; }
    if (!strcmp(op, "show")) {
        char *p = cfg_pem_load(nk);
        printf("%s: %s", argv[1], p ? "present" : "absent");
        if (p) { printf(", %u bytes\n", (unsigned)strlen(p)); memset(p, 0, strlen(p)); free(p); } else printf("\n");
        return 0;
    }
    printf("usage: pem <cert|key> <begin|add B64|save|clear|show>\n");
    return 1;
}

static int c_ota(int argc, char **argv) { g_ota_req = true; printf("OTA check requested\n"); return 0; }

static int c_sleep(int argc, char **argv) { g_sleep_req = true; printf("OK\n"); return 0; }
static int c_shot(int argc, char **argv)
{
    if (!display_lock(2000)) { printf("busy\n"); return 1; }
    display_shot();
    display_unlock();
    return 0;
}
static int c_page(int argc, char **argv)
{
    if (argc < 2) return 1;
    if (display_lock(1000)) { ui_set_page(argv[1]); display_unlock(); }
    printf("OK\n");
    return 0;
}
static int c_diag(int argc, char **argv)
{
    if (display_lock(1000)) { ui_toggle_diag(); display_unlock(); }
    printf("OK\n");
    return 0;
}
static int c_scan(int argc, char **argv) { net_scan_print(); return 0; }
static int c_reboot(int argc, char **argv) { esp_restart(); return 0; }

void console_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "dash>";
    rc.max_cmdline_length = 256;
    rc.task_stack_size = 8192;
    esp_console_dev_uart_config_t uc = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uc, &rc, &repl));
    const esp_console_cmd_t cmds[] = {
        {.command = "cfg", .help = "show config (secrets hidden)", .func = c_cfg},
        {.command = "set", .help = "set <key> <value>: ssid0..4 pass0..4 url token idle_s check_s quiet_start quiet_end poll_s touch_wake", .func = c_set},
        {.command = "ackclear", .help = "forget acknowledged alert ids (next CHECK re-wakes)", .func = c_ackclear},
        {.command = "pem", .help = "pem <cert|key> <begin|add B64|save|clear|show> (mTLS client cert)", .func = c_pem},
        {.command = "ota", .help = "check for a firmware update now", .func = c_ota},
        {.command = "sleep", .help = "go to deep sleep now", .func = c_sleep},
        {.command = "shot", .help = "dump frame buffer (RLE+base64)", .func = c_shot},
        {.command = "page", .help = "page <ambient|homelab|printer|power>", .func = c_page},
        {.command = "diag", .help = "toggle diagnostics overlay", .func = c_diag},
        {.command = "wifiscan", .help = "scan 2.4 GHz networks", .func = c_scan},
        {.command = "reboot", .help = "restart", .func = c_reboot},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) esp_console_cmd_register(&cmds[i]);
    esp_console_register_help_command();
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
