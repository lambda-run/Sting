#ifndef STING_OPENSSL_PLATFORM_H
#define STING_OPENSSL_PLATFORM_H

#if defined(__APPLE__)
#ifndef ST_OPENSSL_PREFIX
#error "Set ST_OPENSSL_PREFIX to the OpenSSL 3 installation (normally supplied by Make)"
#endif
_Static_assert(sizeof(ST_OPENSSL_PREFIX) > 1, "Set OPENSSL_PREFIX to the OpenSSL 3 installation");
#ifndef ST_OPENSSL_CRYPTO
#define ST_OPENSSL_CRYPTO ST_OPENSSL_PREFIX "/lib/libcrypto.3.dylib"
#endif
#ifndef ST_OPENSSL_SSL
#define ST_OPENSSL_SSL ST_OPENSSL_PREFIX "/lib/libssl.3.dylib"
#endif
#define ST_OPENSSL_TOOL ST_OPENSSL_PREFIX "/bin/openssl"
#else
#ifndef ST_OPENSSL_CRYPTO
#define ST_OPENSSL_CRYPTO "libcrypto.so.3"
#endif
#ifndef ST_OPENSSL_SSL
#define ST_OPENSSL_SSL "libssl.so.3"
#endif
#define ST_OPENSSL_TOOL "openssl"
#endif

#endif
