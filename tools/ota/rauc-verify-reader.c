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

int main(int argc, char **argv)
{
    if (argc != 3 || !limits())
        return 10;
    int input = descriptor(argv[1], 512 * 1024 * 1024);
    int keyring = descriptor(argv[2], 64 * 1024);
    if (input < 0 || keyring < 0 || input == keyring)
        return 10;
    g_autofree gchar *input_path = g_strdup_printf("/proc/self/fd/%d", input);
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
    /* Same rewrite as RAUC config_file.c: codesign -> private registered ID. */
    config->keyring_check_purpose = g_strdup("codesign-rauc");
    config->use_bundle_signing_time = FALSE;
    if (!parse_bundle_formats(&config->bundle_formats_mask, "verity", &error))
        return 11;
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
    RaucManifest *manifest = bundle->manifest;
    GHashTable *product_meta = manifest->meta ? g_hash_table_lookup(manifest->meta, "sbk-edge") : NULL;
    const gchar *product_hash = product_meta ? g_hash_table_lookup(product_meta, "release-manifest-sha256") : NULL;
    if (!bounded(product_hash, 64) || !bounded(manifest->hash, 64) ||
            !bounded(manifest->update_compatible, 64) || !bounded(manifest->update_version, 64))
        return 14;
    gint64 valid_from = INT64_MIN, valid_until = INT64_MAX;
    int chain_size = bundle->verified_chain ? sk_X509_num(bundle->verified_chain) : 0;
    if (chain_size <= 0)
        return 14;
    for (int n = 0; n < chain_size; ++n) {
        X509 *certificate = sk_X509_value(bundle->verified_chain, n);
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
    field(builder, "protocol", "sbk.edge.rauc-reader.v2");
    field(builder, "manifest_sha256", product_hash);
    field(builder, "rauc_manifest_sha256", manifest->hash);
    field(builder, "compatible", manifest->update_compatible);
    field(builder, "version", manifest->update_version);
    json_builder_set_member_name(builder, "valid_from_utc_ms");
    json_builder_add_int_value(builder, valid_from);
    json_builder_set_member_name(builder, "valid_until_utc_ms");
    json_builder_add_int_value(builder, valid_until);
    json_builder_end_object(builder);
    g_autoptr(JsonNode) root = json_builder_get_root(builder);
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, root);
    g_autofree gchar *json = json_generator_to_data(generator, NULL);
    g_print("%s\n", json);
    return 0;
}
