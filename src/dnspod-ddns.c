#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/opensslv.h>
#include <openssl/sha.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Site-specific values are supplied by config/config.mk at build time. */
#ifndef DNSPOD_DOMAIN
#define DNSPOD_DOMAIN ""
#endif
#ifndef DNSPOD_SUBDOMAIN
#define DNSPOD_SUBDOMAIN ""
#endif
#ifndef DNSPOD_RECORD_LINE
#define DNSPOD_RECORD_LINE ""
#endif
#ifndef DNSPOD_RECORD_ID
#define DNSPOD_RECORD_ID UINT64_C(0)
#endif
#ifndef IP_CHECK_URL
#define IP_CHECK_URL ""
#endif

#define API_URL      "https://dnspod.tencentcloudapi.com/"
#define API_HOST     "dnspod.tencentcloudapi.com"
#define API_SERVICE  "dnspod"
#define API_ACTION   "ModifyDynamicDNS"
#define API_VERSION  "2021-03-23"
#define USER_AGENT   "erx-dnspod-ddns/1.0"

#ifndef DDNS_DEMO_PROFILE
#define DDNS_DEMO_PROFILE 0
#endif

#define STATE_DIRECTORY       "/config/dnspod-ddns"
#define STATE_FILE            STATE_DIRECTORY "/last"
#define STATE_MAX_AGE_SECONDS (24 * 60 * 60)

struct fixed_buffer {
    char *data;
    size_t capacity;
    size_t length;
    int overflow;
};

static size_t write_fixed(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    struct fixed_buffer *buf = (struct fixed_buffer *)userdata;
    size_t bytes;

    if (size != 0 && nmemb > SIZE_MAX / size) {
        buf->overflow = 1;
        return 0;
    }
    bytes = size * nmemb;
    if (bytes > buf->capacity - buf->length - 1) {
        buf->overflow = 1;
        return 0;
    }
    memcpy(buf->data + buf->length, ptr, bytes);
    buf->length += bytes;
    buf->data[buf->length] = '\0';
    return bytes;
}

static int append_header(struct curl_slist **headers, const char *value)
{
    struct curl_slist *next = curl_slist_append(*headers, value);
    if (next == NULL) {
        return -1;
    }
    *headers = next;
    return 0;
}

static void trim_ascii_whitespace(char *text)
{
    char *start = text;
    char *end;

    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') {
        ++start;
    }
    if (start != text) {
        memmove(text, start, strlen(start) + 1);
    }
    end = text + strlen(text);
    while (end > text &&
           (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        --end;
    }
    *end = '\0';
}

static int canonicalize_global_ipv6(const char *input, char output[INET6_ADDRSTRLEN])
{
    struct in6_addr address;

    if (inet_pton(AF_INET6, input, &address) != 1) {
        fprintf(stderr, "IP endpoint did not return a valid IPv6 address: %s\n", input);
        return -1;
    }

    /* A public DNS AAAA record should use global unicast space 2000::/3. */
    if ((address.s6_addr[0] & 0xe0U) != 0x20U) {
        fprintf(stderr, "Refusing non-global IPv6 address: %s\n", input);
        return -1;
    }
    if (inet_ntop(AF_INET6, &address, output, INET6_ADDRSTRLEN) == NULL) {
        fprintf(stderr, "inet_ntop failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

static int fetch_public_ipv6(char output[INET6_ADDRSTRLEN])
{
    CURL *curl = NULL;
    CURLcode result;
    long http_status = 0;
    char response[256] = {0};
    struct fixed_buffer body = {response, sizeof(response), 0, 0};
    int rc = -1;

    curl = curl_easy_init();
    if (curl == NULL) {
        fprintf(stderr, "curl_easy_init failed\n");
        return -1;
    }

    curl_easy_setopt(curl, CURLOPT_URL, IP_CHECK_URL);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V6);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_fixed);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);

    result = curl_easy_perform(curl);
    if (result != CURLE_OK) {
        fprintf(stderr, "IPv6 lookup failed: %s%s\n", curl_easy_strerror(result),
                body.overflow ? " (response was too large)" : "");
        goto done;
    }
    if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status) != CURLE_OK ||
        http_status < 200 || http_status >= 300) {
        fprintf(stderr, "IPv6 lookup returned HTTP %ld\n", http_status);
        goto done;
    }

    trim_ascii_whitespace(response);
    rc = canonicalize_global_ipv6(response, output);

done:
    curl_easy_cleanup(curl);
    return rc;
}

static void hex_encode(const unsigned char *input, size_t input_length, char *output)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;

    for (i = 0; i < input_length; ++i) {
        output[i * 2] = digits[input[i] >> 4];
        output[i * 2 + 1] = digits[input[i] & 0x0fU];
    }
    output[input_length * 2] = '\0';
}

static int sha256_hex(const char *input, char output[SHA256_DIGEST_LENGTH * 2 + 1])
{
    unsigned char digest[SHA256_DIGEST_LENGTH];

    if (SHA256((const unsigned char *)input, strlen(input), digest) == NULL) {
        return -1;
    }
    hex_encode(digest, sizeof(digest), output);
    return 0;
}

static int hmac_sha256(const unsigned char *key, size_t key_length,
                       const char *input, unsigned char output[SHA256_DIGEST_LENGTH])
{
    unsigned int output_length = 0;
    size_t input_length = strlen(input);

    if (key_length > INT_MAX || input_length > INT_MAX) {
        return -1;
    }
#if OPENSSL_VERSION_NUMBER < 0x10100000L
    if (HMAC(EVP_sha256(), key, (int)key_length,
             (const unsigned char *)input, (int)input_length,
#else
    if (HMAC(EVP_sha256(), key, (int)key_length,
             (const unsigned char *)input, input_length,
#endif
             output, &output_length) == NULL || output_length != SHA256_DIGEST_LENGTH) {
        return -1;
    }
    return 0;
}

static void secure_zero(void *memory, size_t length)
{
    volatile unsigned char *p = (volatile unsigned char *)memory;
    while (length-- > 0) {
        *p++ = 0;
    }
}

static int make_authorization(const char *secret_id, const char *secret_key,
                              const char *payload, time_t now,
                              char timestamp[32], char authorization[768])
{
    static const char canonical_headers[] =
        "content-type:application/json; charset=utf-8\n"
        "host:" API_HOST "\n"
        "x-tc-action:modifydynamicdns\n";
    static const char signed_headers[] = "content-type;host;x-tc-action";
    struct tm utc;
    char date[16];
    char payload_hash[SHA256_DIGEST_LENGTH * 2 + 1];
    char canonical_request[1024];
    char canonical_hash[SHA256_DIGEST_LENGTH * 2 + 1];
    char credential_scope[128];
    char string_to_sign[512];
    unsigned char k_date[SHA256_DIGEST_LENGTH];
    unsigned char k_service[SHA256_DIGEST_LENGTH];
    unsigned char k_signing[SHA256_DIGEST_LENGTH];
    unsigned char signature_bytes[SHA256_DIGEST_LENGTH];
    char signature[SHA256_DIGEST_LENGTH * 2 + 1];
    unsigned char *tc3_key = NULL;
    size_t secret_key_length = strlen(secret_key);
    int written;
    int rc = -1;

    memset(k_date, 0, sizeof(k_date));
    memset(k_service, 0, sizeof(k_service));
    memset(k_signing, 0, sizeof(k_signing));
    memset(signature_bytes, 0, sizeof(signature_bytes));

    if (gmtime_r(&now, &utc) == NULL || strftime(date, sizeof(date), "%Y-%m-%d", &utc) == 0) {
        fprintf(stderr, "Could not format UTC date\n");
        goto done;
    }
    written = snprintf(timestamp, 32, "%lld", (long long)now);
    if (written < 0 || written >= 32) {
        goto done;
    }
    if (sha256_hex(payload, payload_hash) != 0) {
        goto done;
    }

    written = snprintf(canonical_request, sizeof(canonical_request),
                       "POST\n/\n\n%s\n%s\n%s",
                       canonical_headers, signed_headers, payload_hash);
    if (written < 0 || (size_t)written >= sizeof(canonical_request) ||
        sha256_hex(canonical_request, canonical_hash) != 0) {
        goto done;
    }
    written = snprintf(credential_scope, sizeof(credential_scope),
                       "%s/%s/tc3_request", date, API_SERVICE);
    if (written < 0 || (size_t)written >= sizeof(credential_scope)) {
        goto done;
    }
    written = snprintf(string_to_sign, sizeof(string_to_sign),
                       "TC3-HMAC-SHA256\n%s\n%s\n%s",
                       timestamp, credential_scope, canonical_hash);
    if (written < 0 || (size_t)written >= sizeof(string_to_sign)) {
        goto done;
    }

    if (secret_key_length > INT_MAX - 3) {
        fprintf(stderr, "Secret key is unexpectedly long\n");
        goto done;
    }
    tc3_key = (unsigned char *)malloc(secret_key_length + 3);
    if (tc3_key == NULL) {
        fprintf(stderr, "Out of memory\n");
        goto done;
    }
    memcpy(tc3_key, "TC3", 3);
    memcpy(tc3_key + 3, secret_key, secret_key_length);

    if (hmac_sha256(tc3_key, secret_key_length + 3, date, k_date) != 0 ||
        hmac_sha256(k_date, sizeof(k_date), API_SERVICE, k_service) != 0 ||
        hmac_sha256(k_service, sizeof(k_service), "tc3_request", k_signing) != 0 ||
        hmac_sha256(k_signing, sizeof(k_signing), string_to_sign, signature_bytes) != 0) {
        fprintf(stderr, "HMAC-SHA256 failed\n");
        goto done;
    }
    hex_encode(signature_bytes, sizeof(signature_bytes), signature);

    written = snprintf(authorization, 768,
                       "TC3-HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s",
                       secret_id, credential_scope, signed_headers, signature);
    if (written < 0 || written >= 768) {
        fprintf(stderr, "Authorization header is too long\n");
        goto done;
    }
    rc = 0;

done:
    if (tc3_key != NULL) {
        secure_zero(tc3_key, secret_key_length + 3);
        free(tc3_key);
    }
    secure_zero(k_date, sizeof(k_date));
    secure_zero(k_service, sizeof(k_service));
    secure_zero(k_signing, sizeof(k_signing));
    secure_zero(signature_bytes, sizeof(signature_bytes));
    return rc;
}

static int update_dnspod(const char *payload, const char *secret_id, const char *secret_key,
                         int verbose)
{
    CURL *curl = NULL;
    struct curl_slist *headers = NULL;
    CURLcode result;
    long http_status = 0;
    time_t now;
    char timestamp[32];
    char authorization[768];
    char authorization_header[800];
    char timestamp_header[64];
    char response[16384] = {0};
    struct fixed_buffer body = {response, sizeof(response), 0, 0};
    int written;
    int rc = -1;

    now = time(NULL);
    if (now == (time_t)-1 || now < (time_t)1609459200) {
        fprintf(stderr, "System clock is invalid; TC3 signing requires accurate time\n");
        return -1;
    }
    if (make_authorization(secret_id, secret_key, payload, now,
                           timestamp, authorization) != 0) {
        fprintf(stderr, "Could not create TC3 authorization\n");
        return -1;
    }

    written = snprintf(authorization_header, sizeof(authorization_header),
                       "Authorization: %s", authorization);
    if (written < 0 || (size_t)written >= sizeof(authorization_header)) {
        goto done;
    }
    written = snprintf(timestamp_header, sizeof(timestamp_header),
                       "X-TC-Timestamp: %s", timestamp);
    if (written < 0 || (size_t)written >= sizeof(timestamp_header)) {
        goto done;
    }

    if (append_header(&headers, authorization_header) != 0 ||
        append_header(&headers, "Content-Type: application/json; charset=utf-8") != 0 ||
        append_header(&headers, "Host: " API_HOST) != 0 ||
        append_header(&headers, "X-TC-Action: " API_ACTION) != 0 ||
        append_header(&headers, timestamp_header) != 0 ||
        append_header(&headers, "X-TC-Version: " API_VERSION) != 0 ||
        append_header(&headers, "Expect:") != 0) {
        fprintf(stderr, "Could not allocate HTTP headers\n");
        goto done;
    }

    curl = curl_easy_init();
    if (curl == NULL) {
        fprintf(stderr, "curl_easy_init failed\n");
        goto done;
    }
    if (strlen(payload) > LONG_MAX) {
        fprintf(stderr, "Payload is too large\n");
        goto done;
    }

    curl_easy_setopt(curl, CURLOPT_URL, API_URL);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(payload));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_fixed);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);

    result = curl_easy_perform(curl);
    if (result != CURLE_OK) {
        fprintf(stderr, "DNSPod request failed: %s%s\n", curl_easy_strerror(result),
                body.overflow ? " (response was too large)" : "");
        goto done;
    }
    if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status) != CURLE_OK ||
        http_status < 200 || http_status >= 300) {
        fprintf(stderr, "DNSPod returned HTTP %ld: %s\n", http_status, response);
        goto done;
    }
    if (strstr(response, "\"Error\":") != NULL) {
        fprintf(stderr, "DNSPod API error: %s\n", response);
        goto done;
    }
    if (strstr(response, "\"RequestId\"") == NULL) {
        fprintf(stderr, "Unexpected DNSPod response: %s\n", response);
        goto done;
    }

    if (verbose) {
        printf("DNSPod response: %s\n", response);
    } else {
        printf("Updated %s.%s successfully\n", DNSPOD_SUBDOMAIN, DNSPOD_DOMAIN);
    }
    rc = 0;

done:
    secure_zero(authorization, sizeof(authorization));
    secure_zero(authorization_header, sizeof(authorization_header));
    if (curl != NULL) {
        curl_easy_cleanup(curl);
    }
    curl_slist_free_all(headers);
    return rc;
}

static int state_is_fresh(const char *ipv6, time_t now)
{
    FILE *file;
    long long saved_at;
    char saved_ipv6[INET6_ADDRSTRLEN];
    char trailing;
    struct in6_addr parsed;

    file = fopen(STATE_FILE, "r");
    if (file == NULL) {
        return 0;
    }
    if (fscanf(file, "%lld %45s %c", &saved_at, saved_ipv6, &trailing) != 2) {
        fclose(file);
        return 0;
    }
    fclose(file);

    if (inet_pton(AF_INET6, saved_ipv6, &parsed) != 1 || saved_at < 0 ||
        saved_at > (long long)now) {
        return 0;
    }
    return strcmp(saved_ipv6, ipv6) == 0 &&
           (long long)now - saved_at < STATE_MAX_AGE_SECONDS;
}

static int save_state(const char *ipv6, time_t now)
{
    char temporary[256];
    FILE *file = NULL;
    int fd;
    int written;
    int failed = 0;

    if (mkdir(STATE_DIRECTORY, 0700) != 0 && errno != EEXIST) {
        fprintf(stderr, "Could not create %s: %s\n", STATE_DIRECTORY, strerror(errno));
        return -1;
    }
    written = snprintf(temporary, sizeof(temporary), "%s.tmp.%ld",
                       STATE_FILE, (long)getpid());
    if (written < 0 || (size_t)written >= sizeof(temporary)) {
        return -1;
    }
    file = fopen(temporary, "w");
    if (file == NULL) {
        fprintf(stderr, "Could not write DDNS state: %s\n", strerror(errno));
        return -1;
    }
    fd = fileno(file);
    if (fd < 0 || fchmod(fd, 0600) != 0 ||
        fprintf(file, "%lld %s\n", (long long)now, ipv6) < 0) {
        failed = 1;
    }
    if (!failed && (fflush(file) != 0 || fsync(fd) != 0)) {
        failed = 1;
    }
    if (fclose(file) != 0) {
        failed = 1;
    }
    file = NULL;
    if (failed) {
        fprintf(stderr, "Could not persist DDNS state: %s\n", strerror(errno));
        unlink(temporary);
        return -1;
    }
    if (rename(temporary, STATE_FILE) != 0) {
        fprintf(stderr, "Could not install DDNS state: %s\n", strerror(errno));
        unlink(temporary);
        return -1;
    }
    return 0;
}

static void print_usage(const char *program)
{
    fprintf(stderr, "Usage: %s [--print-ip|--dry-run|--force|--verbose]\n", program);
}

int main(int argc, char **argv)
{
    const char *secret_id;
    const char *secret_key;
    char ipv6[INET6_ADDRSTRLEN];
    char payload[512];
    int written;
    int print_only = 0;
    int dry_run = 0;
    int force = DDNS_DEMO_PROFILE;
    int verbose = DDNS_DEMO_PROFILE;
    int rc = EXIT_FAILURE;
    time_t now;

    if (argc == 2 && strcmp(argv[1], "--print-ip") == 0) {
        print_only = 1;
    } else if (argc == 2 && strcmp(argv[1], "--dry-run") == 0) {
        dry_run = 1;
    } else if (argc == 2 && strcmp(argv[1], "--force") == 0) {
        force = 1;
    } else if (argc == 2 && strcmp(argv[1], "--verbose") == 0) {
        verbose = 1;
    } else if (argc != 1) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    if (DNSPOD_DOMAIN[0] == '\0' || DNSPOD_SUBDOMAIN[0] == '\0' ||
        DNSPOD_RECORD_LINE[0] == '\0' || DNSPOD_RECORD_ID == UINT64_C(0) ||
        IP_CHECK_URL[0] == '\0') {
        fprintf(stderr, "Build configuration is missing; copy config/config.mk.example "
                        "to config/config.mk and set all values\n");
        return EXIT_FAILURE;
    }
    if (strncmp(IP_CHECK_URL, "https://", 8) != 0) {
        fprintf(stderr, "DDNS_IP_CHECK_URL must use HTTPS\n");
        return EXIT_FAILURE;
    }

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        fprintf(stderr, "curl_global_init failed\n");
        return EXIT_FAILURE;
    }
    if (fetch_public_ipv6(ipv6) != 0) {
        goto done;
    }
    if (verbose) {
        printf("Detected public IPv6: %s\n", ipv6);
    }
    if (print_only) {
        puts(ipv6);
        rc = EXIT_SUCCESS;
        goto done;
    }

    written = snprintf(payload, sizeof(payload),
                       "{\"Domain\":\"%s\",\"SubDomain\":\"%s\","
                       "\"RecordId\":%" PRIu64 ",\"RecordLine\":\"%s\",\"Value\":\"%s\"}",
                       DNSPOD_DOMAIN, DNSPOD_SUBDOMAIN, DNSPOD_RECORD_ID,
                       DNSPOD_RECORD_LINE, ipv6);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        fprintf(stderr, "DNSPod payload is too long\n");
        goto done;
    }
    if (dry_run) {
        puts(payload);
        rc = EXIT_SUCCESS;
        goto done;
    }

    now = time(NULL);
    if (!DDNS_DEMO_PROFILE && !force && now != (time_t)-1 && state_is_fresh(ipv6, now)) {
        if (verbose) {
            printf("Address unchanged; DNSPod update skipped\n");
        }
        rc = EXIT_SUCCESS;
        goto done;
    }

    secret_id = getenv("TENCENTCLOUD_SECRET_ID");
    secret_key = getenv("TENCENTCLOUD_SECRET_KEY");
    if (secret_id == NULL || secret_id[0] == '\0' ||
        secret_key == NULL || secret_key[0] == '\0') {
        fprintf(stderr, "Set TENCENTCLOUD_SECRET_ID and TENCENTCLOUD_SECRET_KEY\n");
        goto done;
    }
    if (verbose) {
        printf("Updating %s.%s on line %s\n",
               DNSPOD_SUBDOMAIN, DNSPOD_DOMAIN, DNSPOD_RECORD_LINE);
    }
    if (update_dnspod(payload, secret_id, secret_key, verbose) == 0) {
        rc = EXIT_SUCCESS;
        if (!DDNS_DEMO_PROFILE && now != (time_t)-1 && save_state(ipv6, now) != 0) {
            /* DNS was updated successfully; a missing cache must not turn that into failure. */
            fprintf(stderr, "Warning: DNS updated, but state cache was not saved\n");
        }
    }

done:
    curl_global_cleanup();
    /*
     * EdgeOS 2.x on ER-X can fault in glibc's final stdio teardown after
     * libcurl has loaded its TLS dependency stack.  All owned resources have
     * already been released explicitly, so flush stdio and bypass that faulty
     * process-exit cleanup path.
     */
    if (fflush(NULL) != 0 && rc == EXIT_SUCCESS) {
        rc = EXIT_FAILURE;
    }
    _exit(rc);
}
