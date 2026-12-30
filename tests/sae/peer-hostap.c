/*
 * Optional offline interoperability peer for the driver tests. Link against
 * hostapd's common SAE code. Only synthetic test credentials are used here.
 * No radios, system services or saved networks are involved.
 */
#include "utils/includes.h"
#include "utils/common.h"
#include "utils/wpabuf.h"
#include "common/sae.h"

static void packet(const unsigned char *p, size_t n)
{
    printf("%zu\n", n);
    if (fwrite(p, 1, n, stdout) != n)
        abort();
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc != 4 && argc != 5)
        return 2;
    const int group = atoi(argv[1]), h2e = atoi(argv[2]);
    const char *id = argv[3][0] ? argv[3] : NULL;
    const u8 ap[6] = { 2, 3, 5, 7, 11, 13 };
    const u8 sta[6] = { 2, 4, 6, 8, 10, 12 };
    const u8 *password = (const u8 *)(argc == 5 ? argv[4] : "sae-driver-test");
    const u8 *ssid = (const u8 *)(argc == 5 ? "SAE-PK test" : "Offline SAE");
    struct sae_pk *pk = NULL;
    if (argc == 5 && (!getenv("HWSIM_PK_EXAMPLE") ||
                      !(pk = sae_parse_pk(getenv("HWSIM_PK_EXAMPLE")))))
        return 10;
    int groups[] = { group, 0 };
    struct sae_data s = {0};
    struct sae_pt *pt = NULL;
    struct wpabuf *commit = wpabuf_alloc(2048), *confirm = wpabuf_alloc(2048);
    unsigned char frame[2048];
    size_t n;
    int offset = 0;
    wpa_debug_level = MSG_ERROR;
    if (!commit || !confirm || sae_set_group(&s, group))
        return 3;
    if (h2e) {
        pt = sae_derive_pt(groups, ssid, strlen((const char *)ssid), password, strlen((const char *)password), id);
        if (!pt || sae_prepare_commit_pt(&s, pt, ap, sta, NULL, pk))
            return 4;
    } else if (sae_prepare_commit(ap, sta, password, strlen((const char *)password), &s))
        return 5;
    /* hostapd's AP code supplies these separately from sae_prepare_commit_pt. */
    memcpy(s.tmp->own_addr, ap, sizeof(ap));
    memcpy(s.tmp->peer_addr, sta, sizeof(sta));
    s.pk = pk != NULL;
    if (sae_write_commit(&s, commit, NULL, id))
        return 6;
    if (scanf("%zu", &n) != 1 || getchar() != '\n' || n > sizeof(frame) ||
        fread(frame, 1, n, stdin) != n)
        return 7;
    if (sae_parse_commit(&s, frame, n, NULL, NULL, groups, h2e, &offset) ||
        sae_process_commit(&s) || sae_write_confirm(&s, confirm))
        return 8;
    packet(wpabuf_head(commit), wpabuf_len(commit));
    packet(wpabuf_head(confirm), wpabuf_len(confirm));
    packet(s.pmk, s.pmk_len);
    packet(s.pmkid, sizeof(s.pmkid));
    if (scanf("%zu", &n) != 1 || getchar() != '\n' || n > sizeof(frame) ||
        fread(frame, 1, n, stdin) != n ||
        sae_check_confirm(&s, frame, n, &offset))
        return 9;
    wpabuf_free(commit);
    wpabuf_free(confirm);
    sae_deinit_pt(pt);
    sae_clear_data(&s);
    sae_deinit_pk(pk);
    return 0;
}
