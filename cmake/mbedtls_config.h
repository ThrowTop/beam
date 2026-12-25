/* On top of Mbed TLS's defaults: what libdatachannel needs, and DTLS 1.2 only. */
#define MBEDTLS_SSL_DTLS_SRTP
#undef MBEDTLS_SSL_PROTO_TLS1_3
