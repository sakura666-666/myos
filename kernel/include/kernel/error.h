/* 定义跨模块使用的内核错误码。 */

#ifndef EASTOS_ERROR_H
#define EASTOS_ERROR_H
/* 内核接口返回负错误码。预留模块不能伪装成成功。 */
enum { K_OK = 0, K_ENOENT = 2, K_EBADF = 9, K_EAGAIN = 11, K_EEXIST = 17, K_ENOSPC = 28,
       K_EINVAL = 22, K_ENOMEM = 12, K_ENOSYS = 38,
       K_ENOTDIR = 20, K_EISDIR = 21, K_ENOTEMPTY = 39 };
#endif
