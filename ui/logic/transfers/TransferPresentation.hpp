// How a transfer is named and pictured wherever it is shown.
#pragma once

#include "logic/transfers/TransferTypes.hpp"

#include <QString>

[[nodiscard]] QString transferName(const TransferTask &task);
[[nodiscard]] QString transferStatusText(TransferTask::Status status);
// The icon of what the task does.
[[nodiscard]] QString transferIconPath(TransferTask::Type type);
