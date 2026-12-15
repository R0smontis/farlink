#ifndef CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_FOLDERS_H_
#define CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_FOLDERS_H_

#include <string>

namespace crossdesk::shell_drag {

// Resolve native user folders on the host, including redirected Windows
// folders. The controller validates each candidate before accepting a drop.
enum class UserFolder { Desktop, Downloads };
std::string UserFolderPath(UserFolder folder);

}  // namespace crossdesk::shell_drag

#endif  // CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_FOLDERS_H_
