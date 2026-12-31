#pragma once

#include "openscp/RemoteError.hpp"

#include <string>

struct _LIBSSH2_SESSION;
struct _LIBSSH2_SFTP;

namespace openscp::libssh2detail {

RemoteError classifyFailure(const std::string &message,
                            _LIBSSH2_SESSION *session,
                            _LIBSSH2_SFTP *sftp = nullptr,
                            bool mutation = false,
                            const RemoteError *fallback = nullptr);

// The code the server answered the last SFTP request with, or LIBSSH2_FX_OK
// when that failed for another reason, such as a lost connection. libssh2 1.10
// would still give the code of an earlier request.
unsigned long lastSftpError(_LIBSSH2_SESSION *session, _LIBSSH2_SFTP *sftp);

} // namespace openscp::libssh2detail
