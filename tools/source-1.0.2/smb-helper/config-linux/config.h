/* SPDX-License-Identifier: MIT */
/* TrinityX360 fix 251: libsmb2 config.h for smb-helper.elf, written for build-smb-helper.sh
 * (libsmb2 is built without its CMake: NTLMSSP only, no Kerberos, QUIC, RDMA or OpenSSL). */
#ifndef TXSM_LIBSMB2_CONFIG_H
#define TXSM_LIBSMB2_CONFIG_H
#define HAVE_ARPA_INET_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_POLL_H 1
#define HAVE_SOCKADDR_STORAGE 1
#define HAVE_STRUCT_ADDRINFO 1
#define HAVE_STRUCT_IOVEC 1
#define HAVE_LINGER 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UIO_H 1
#define HAVE_TIME_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_UNISTD_H 1
#define HAVE_DEV_URANDOM 1
#define STDC_HEADERS 1
/* Linux, for the host check against Samba (tools/check-smb-helper-samba.sh). */
#define HAVE_GETRANDOM 1
#define HAVE_SYS_RANDOM_H 1
#endif
