/* CoreVideo's additions to the stock Mbed TLS 3.6 configuration
 * (MBEDTLS_USER_CONFIG_FILE, applied after mbedtls_config.h; Mbed TLS files
 * themselves are not modified). Used by native/cmake/CoreVideoWebRtc.cmake.
 *
 * libdatachannel's DTLS-SRTP transport (WebRTC media keys, RFC 5764) needs the
 * use_srtp extension, which the default configuration leaves off. */
#define MBEDTLS_SSL_DTLS_SRTP
