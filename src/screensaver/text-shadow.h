/**
 * Copyright (c) 2026 KylinSec Co., Ltd.
 * kiran-screensaver is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 *
 * Author:     liuxinhao <liuxinhao@kylinos.com.cn>
 */

#pragma once

class QWidget;

namespace Kiran
{
namespace ScreenSaver
{
// 为文字控件安装统一样式的阴影；目标已有 Effect 时保持原样
// 仅用于屏保自身的不透明或模糊背景控件，认证插件自行管理文字样式。
void installTextShadow(QWidget *target);
}  // namespace ScreenSaver
}  // namespace Kiran
