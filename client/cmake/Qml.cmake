# QML 清单决定哪些组件进入应用模块。移动页面时要同时核对这里与页面加载路径。

set(YUNJIAN_QML_FILES
    # app
    qml/app/WorkspaceNavigation.qml
    qml/app/WindowHeader.qml
    qml/app/Main.qml
    qml/app/ChatWindow.qml
    qml/app/WorkspaceLookup.qml
    qml/app/SideButton.qml
    qml/app/SpineRibbon.qml
    # auth
    qml/auth/AuthPage.qml
    qml/auth/AuthDraft.qml
    qml/auth/Login.qml
    qml/auth/Register.qml
    qml/auth/Reset.qml
    qml/auth/CodeButton.qml
    # chat
    qml/chat/ChatMessageDelegate.qml
    qml/chat/ChatComposerTools.qml
    qml/chat/ChatJumpControls.qml
    qml/chat/ChatRecordPopup.qml
    qml/chat/ConversationList.qml
    qml/chat/ChatPage.qml
    qml/chat/ChatTimeline.qml
    qml/chat/MessageListView.qml
    qml/chat/MessageSearchPanel.qml
    qml/chat/ChatBubble.qml
    qml/chat/MediaBubble.qml
    qml/chat/ForwardDialog.qml
    qml/chat/ViewerOverlay.qml
    qml/chat/RulePaper.qml
    qml/chat/PostmarkDivider.qml
    # contacts
    qml/contacts/ContactGroupList.qml
    qml/contacts/ContactFriendList.qml
    qml/contacts/AddFriendPopover.qml
    qml/contacts/ApplyFriendPage.qml
    qml/contacts/CreateGroupDialog.qml
    qml/contacts/FriendDialogs.qml
    qml/contacts/FriendInfoPage.qml
    qml/contacts/GroupInfoPage.qml
    qml/contacts/TagEditor.qml
    qml/contacts/TagFilterPopover.qml
    # settings
    qml/settings/AboutDialog.qml
    qml/settings/GeneralSettingsPage.qml
    qml/settings/SettingsPanel.qml
    qml/settings/SettingsRailRow.qml
    qml/settings/SettingsRow.qml
    qml/settings/UserInfoPage.qml
    qml/settings/CloseAccountDialog.qml
    qml/settings/ProfileDialogs.qml
    # theme
    qml/theme/Theme.qml
    qml/theme/ThemePreview.qml
    qml/theme/ThemePreviewScene.qml
    qml/theme/Emoji.qml
    # components
    qml/components/AppButton.qml
    qml/components/AppScrollBar.qml
    qml/components/AppIcon.qml
    qml/components/AppInput.qml
    qml/components/AppLink.qml
    qml/components/AppTextArea.qml
    qml/components/AppToolTip.qml
    qml/components/Avatar.qml
    qml/components/AvatarAction.qml
    qml/components/AvatarEditor.qml
    qml/components/ConfirmDialog.qml
    qml/components/ContextMenu.qml
    qml/components/ConversationMuteRow.qml
    qml/components/EditableField.qml
    qml/components/PageHeader.qml
    qml/components/PopoverFrame.qml
    qml/components/PaperCompanion.qml
    qml/components/EnvelopeSeal.qml
    qml/components/SearchField.qml
    qml/components/Spacer.qml
    qml/components/ToolIcon.qml
)

# 保持同一个 QML 模块内的资源相对路径，Loader 与隐式导入共用同一资源目录。
foreach(file IN LISTS YUNJIAN_QML_FILES)
    get_filename_component(name "${file}" NAME)
    set_source_files_properties("${file}" PROPERTIES QT_RESOURCE_ALIAS "qml/${name}")
endforeach()

set_source_files_properties(
    qml/theme/Theme.qml
    qml/theme/Emoji.qml
    qml/auth/AuthDraft.qml
    PROPERTIES QT_QML_SINGLETON_TYPE TRUE
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${YUNJIAN_QML_FILES})

qt_add_qml_module(yunjian
    URI YunJian
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    QML_FILES ${YUNJIAN_QML_FILES}
    SOURCES ${BRIDGE_HEADERS}
)
