#pragma once
#include <stddef.h>
// tls over a byte pipe: rd/wr move raw bytes over tcp (return bytes moved, -1 = closed)
int tls_open(const char* host, int (*rd)(void*, unsigned char*, size_t), int (*wr)(void*, const unsigned char*, size_t));
int tls_write(const void* data, int n);     // 1 = sent
int tls_read(void* buf, int max);           // bytes, -1 = closed or failed
const char* tls_error(void);                // 0 = no error, else why it failed
int tls_ended_ok(void);                     // the connection ended without a security problem
