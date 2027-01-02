#pragma once

#include <string>

namespace remoe {

// 仅由本地 Host 安装界面在用户明确勾选并获管理员同意后调用。
// 空串表示安装完成；非空串为错误或需要手动重启的提示。
[[nodiscard]] std::wstring install_signed_vdd();

} // namespace remoe
