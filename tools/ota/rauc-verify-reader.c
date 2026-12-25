/* Read-only bridge to the exact RAUC source pinned in dependencies.lock.json.
 * This executable has no install/Mark interface and grants no durable admission.
 */
#include <errno.h>
#include <fcntl.h>
#include <gio/gfiledescriptorbased.h>
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include "bundle.h"
#include "context.h"
#include "signature.h"

#define HORUS_BENCH "sbk.edge.horus-r1.ota-bench"
#define MIB (1024 * 1024)

static int descriptor(const char *text, off_t maximum)
{
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno || !*text || *end || value < 3 || value > 1023)
        return -1;
    int fd = (int)value;
    int flags = fcntl(fd, F_GETFL);
    struct stat st;
    if (flags < 0 || (flags & O_ACCMODE) != O_RDONLY || fstat(fd, &st) ||
            !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid() ||
            (st.st_mode & 0077) || st.st_size <= 0 || st.st_size > maximum)
        return -1;
    return fd;
}

static gboolean limits(void)
{
    const struct rlimit memory = {96 * 1024 * 1024, 96 * 1024 * 1024};
    const struct rlimit cpu = {15, 15};
    const struct rlimit zero = {0, 0};
    return !setrlimit(RLIMIT_AS, &memory) && !setrlimit(RLIMIT_CPU, &cpu) &&
        !setrlimit(RLIMIT_CORE, &zero) && !setrlimit(RLIMIT_FSIZE, &zero) &&
        !prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
}

static gboolean bounded(const gchar *text, gsize maximum)
{
    return text && *text && strlen(text) <= maximum && g_utf8_validate(text, -1, NULL);
}

static void field(JsonBuilder *builder, const char *name, const char *value)
{
    json_builder_set_member_name(builder, name);
    json_builder_add_string_value(builder, value);
}

static void integer_field(JsonBuilder *builder, const char *name, gint64 value)
{
    json_builder_set_member_name(builder, name);
    json_builder_add_int_value(builder, value);
}

static gboolean pinned_image(const RaucImage *image, const char *filename, goffset maximum)
{
    return !image->artifact && !image->variant && !image->adaptive && !image->convert &&
            !image->hooks.pre_install && !image->hooks.install && !image->hooks.post_install &&
            g_strcmp0(image->filename, filename) == 0 && image->checksum.type == G_CHECKSUM_SHA256 &&
            image->checksum.size > 0 && image->checksum.size <= maximum &&
            bounded(image->checksum.digest, 64) && strlen(image->checksum.digest) == 64 &&
            strspn(image->checksum.digest, "0123456789abcdef") == 64;
}

static gboolean horus_payloads(JsonBuilder *builder, const RaucManifest *manifest, GHashTable *meta)
{
    const char *slot = g_hash_table_lookup(meta, "target-bootname");
    if ((g_strcmp0(slot, "A") && g_strcmp0(slot, "B")) || manifest->handler_name ||
            manifest->hook_name || manifest->hooks.install_check)
        return FALSE;
    const RaucImage *fit = NULL, *rootfs = NULL;
    for (const GList *entry = manifest->images; entry; entry = entry->next) {
        const RaucImage *image = entry->data;
        if (!fit && !g_strcmp0(image->slotclass, "horus-boot") && pinned_image(image, "boot.img", 24 * MIB))
            fit = image;
        else if (!rootfs && !g_strcmp0(image->slotclass, "rootfs") && pinned_image(image, "rootfs.img", 32 * MIB))
            rootfs = image;
        else
            return FALSE;
    }
    if (!fit || !rootfs)
        return FALSE;
    field(builder, "target_bootname", slot);
    field(builder, "fit_sha256", fit->checksum.digest);
    integer_field(builder, "fit_bytes", fit->checksum.size);
    field(builder, "rootfs_sha256", rootfs->checksum.digest);
    integer_field(builder, "rootfs_bytes", rootfs->checksum.size);
    return TRUE;
}
static gboolean utc_ms(const ASN1_TIME *time, gint64 *result)
{
    struct tm parts = {0};
    if (ASN1_TIME_to_tm(time, &parts) != 1)
        return FALSE;
    errno = 0;
    time_t seconds = timegm(&parts);
    if (errno || seconds < INT64_MIN / 1000 || seconds > INT64_MAX / 1000)
        return FALSE;
    *result = (gint64)seconds * 1000;
    return TRUE;
}

static GBytes *retained_cms(int input)
{
    guint32 encoded = 0;
    if (pread(input, &encoded, sizeof(encoded), 0) != sizeof(encoded))
        return NULL;
    const guint32 size = GUINT32_FROM_BE(encoded);
    if (!size || size > 64 * 1024)
        return NULL;
    g_autofree guint8 *bytes = g_malloc(size);
    for (guint32 done = 0; done < size;) {
        const ssize_t read_bytes = pread(input, bytes + done, size - done, sizeof(encoded) + done);
        if (read_bytes <= 0)
            return NULL;
        done += (guint32)read_bytes;
    }
    return g_bytes_new_take(g_steal_pointer(&bytes), size);
}

static int report(const RaucManifest *manifest, STACK_OF(X509) *chain, gboolean retained)
{
    GHashTable *product_meta = manifest->meta ? g_hash_table_lookup(manifest->meta, "sbk-edge") : NULL;
    const gchar *product_hash = product_meta ? g_hash_table_lookup(product_meta, "release-manifest-sha256") : NULL;
    if (!bounded(product_hash, 64) || !bounded(manifest->hash, 64) ||
            !bounded(manifest->update_compatible, 64) || !bounded(manifest->update_version, 64))
        return 14;
    gint64 valid_from = INT64_MIN, valid_until = INT64_MAX;
    int chain_size = chain ? sk_X509_num(chain) : 0;
    if (chain_size <= 0)
        return 14;
    for (int n = 0; n < chain_size; ++n) {
        X509 *certificate = sk_X509_value(chain, n);
        gint64 begin, end;
        if (!utc_ms(X509_get0_notBefore(certificate), &begin) || !utc_ms(X509_get0_notAfter(certificate), &end))
            return 14;
        valid_from = MAX(valid_from, begin);
        valid_until = MIN(valid_until, end);
    }
    if (valid_from >= valid_until)
        return 14;
    g_autoptr(JsonBuilder) builder = json_builder_new();
    json_builder_begin_object(builder);
    const gboolean horus = g_strcmp0(manifest->update_compatible, HORUS_BENCH) == 0;
    if (retained && !horus)
        return 14;
    field(builder, "protocol", retained ? "sbk.edge.horus-retained-reader.v1" :
            (horus ? "sbk.edge.rauc-reader.v3" : "sbk.edge.rauc-reader.v2"));
    field(builder, "manifest_sha256", product_hash);
    field(builder, "rauc_manifest_sha256", manifest->hash);
    field(builder, "compatible", manifest->update_compatible);
    field(builder, "version", manifest->update_version);
    integer_field(builder, "valid_from_utc_ms", valid_from);
    integer_field(builder, "valid_until_utc_ms", valid_until);
    if (horus && !horus_payloads(builder, manifest, product_meta))
        return 14;
    json_builder_end_object(builder);
    g_autoptr(JsonNode) root = json_builder_get_root(builder);
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, root);
    g_autofree gchar *json = json_generator_to_data(generator, NULL);
    g_print("%s\n", json);
    return 0;
}

int main(int argc, char **argv)
{
    const gboolean retained = argc == 4 && strcmp(argv[3], "retained") == 0;
    if ((argc != 3 && !retained) || !limits())
        return 10;
    int input = descriptor(argv[1], retained ? 256 * 1024 : 512 * 1024 * 1024);
    int keyring = descriptor(argv[2], 64 * 1024);
    if (input < 0 || keyring < 0 || input == keyring)
        return 10;
    g_autofree gchar *key_path = g_strdup_printf("/proc/self/fd/%d", keyring);
    RaucContext *context = r_context_conf();
    if (!context)
        return 11;
    context->configmode = R_CONTEXT_CONFIG_MODE_NONE;
    context->keyringpath = g_strdup(key_path);
    g_autoptr(GError) error = NULL;
    if (!r_context_configure(&error))
        return 11;
    RaucConfig *config = r_context()->config;
    config->max_bundle_signature_size = 64 * 1024;
    g_free(config->keyring_check_purpose);
    config->keyring_check_purpose = g_strdup("codesign-rauc");
    config->use_bundle_signing_time = FALSE;
    if (!parse_bundle_formats(&config->bundle_formats_mask, "verity", &error))
        return 11;
    if (retained) {
        g_autoptr(GBytes) signature = retained_cms(input);
        g_autoptr(X509_STORE) store = setup_x509_store(NULL, NULL, &error);
        g_autoptr(CMS_ContentInfo) cms = NULL;
        g_autoptr(GBytes) bytes = NULL;
        g_autoptr(R_X509_STACK) chain = NULL;
        g_autoptr(RaucManifest) manifest = NULL;
        if (!signature || !store || !cms_verify_sig(signature, store, &cms, &bytes, &error) ||
                !cms_get_cert_chain(cms, store, &chain, &error) || !load_manifest_mem(bytes, &manifest, &error) ||
                manifest->bundle_format != R_MANIFEST_FORMAT_VERITY || !check_manifest_external(manifest, &error))
            return 12;
        return report(manifest, chain, TRUE);
    }
    g_autofree gchar *input_path = g_strdup_printf("/proc/self/fd/%d", input);
    g_autoptr(RaucBundle) bundle = NULL;
    if (!check_bundle(input_path, &bundle, CHECK_BUNDLE_DEFAULT, NULL, &error)) {
        g_printerr("Bundle check rejected: %s\n", error ? error->message : "no detail");
        return 12;
    }
    if (!bundle->signature_verified || bundle->verification_disabled ||
            !bundle->manifest || bundle->manifest->bundle_format != R_MANIFEST_FORMAT_VERITY)
        return 12;
    if (!check_bundle_payload(bundle, &error) || !bundle->payload_verified) {
        g_printerr("Payload check rejected: %s\n", error ? error->message : "no detail");
        return 13;
    }
    struct stat original, opened;
    int checked = g_file_descriptor_based_get_fd(G_FILE_DESCRIPTOR_BASED(bundle->stream));
    if (fstat(input, &original) || fstat(checked, &opened) ||
            original.st_dev != opened.st_dev || original.st_ino != opened.st_ino ||
            original.st_size != opened.st_size)
        return 14;
    return report(bundle->manifest, bundle->verified_chain, FALSE);
}
