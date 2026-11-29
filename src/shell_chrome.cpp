// 见 shell_chrome.h。这里只做转发，不含任何绘制逻辑。
#include "shell_chrome.h"

#include "shell_header.h"
#include "shell_scrollbar.h"

namespace shellchrome {

void Install(HWND container, HWND viewRoot, IShellView* view, const Theme* theme) {
    shellheader::Install(container, viewRoot, view, theme);
}

void Repaint(HWND container) {
    shellheader::Repaint(container);
    shellscroll::Repaint(container);
}

void Detach(HWND container) { shellheader::Detach(container); }

}  // namespace shellchrome
