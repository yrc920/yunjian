-- 云笺联调快照：预设账号、好友、申请、会话和消息。
-- 导入：mysql -uroot -p yunjian < backup/yunjian.sql

SET NAMES utf8mb4;
SET TIME_ZONE = '+00:00';

-- 按依赖关系逆序删除，再正序建表。
SET FOREIGN_KEY_CHECKS = 0;
DROP TABLE IF EXISTS `chat_message_archive`;
DROP TABLE IF EXISTS `chat_message`;
DROP TABLE IF EXISTS `conversation_member`;
DROP TABLE IF EXISTS `conversation`;
DROP TABLE IF EXISTS `friend_apply`;
DROP TABLE IF EXISTS `friend`;
DROP TABLE IF EXISTS `user`;
SET FOREIGN_KEY_CHECKS = 1;

-- 账号与公开资料
CREATE TABLE `user` (
  `uid`        int NOT NULL AUTO_INCREMENT COMMENT '账号 UID，注销后仍用于关联历史会话',
  `name`       varchar(64)  NOT NULL DEFAULT '' COMMENT '唯一用户名，可按此搜索账号',
  `email`      varchar(254) NOT NULL DEFAULT '' COMMENT '登录和接收验证码的邮箱',
  `pwd`        varchar(255) NOT NULL DEFAULT '' COMMENT 'Argon2id 密码哈希',
  `nick`       varchar(64)  NOT NULL DEFAULT '' COMMENT '显示昵称，为空时使用用户名',
  `desc`       varchar(255) NOT NULL DEFAULT '' COMMENT '个性签名',
  `sex`        tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 未知，1 男，2 女',
  `icon`       varchar(255) NOT NULL DEFAULT '' COMMENT '头像资源名，为空时由界面显示占位头像',
  `deleted_at` datetime DEFAULT NULL COMMENT '注销时间（UTC），NULL 表示账号未注销',
  PRIMARY KEY (`uid`),
  UNIQUE KEY `uk_user_name` (`name`),
  UNIQUE KEY `uk_user_email` (`email`)
) ENGINE=InnoDB AUTO_INCREMENT=1006 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='账号与公开资料';

-- 按方向保存的好友关系
CREATE TABLE `friend` (
  `self_id`   int NOT NULL COMMENT '保存此方向关系的账号 UID',
  `friend_id` int NOT NULL COMMENT '关系对端的 UID',
  `back`      varchar(64)  NOT NULL DEFAULT '' COMMENT '当前账号给对端的备注，仅本方向可见',
  `tags`      varchar(512) NOT NULL DEFAULT '[]' COMMENT '当前账号给对端添加的标签，保存为 JSON 数组文本',
  PRIMARY KEY (`self_id`, `friend_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='按方向保存的好友关系';

-- 好友申请及处理状态
CREATE TABLE `friend_apply` (
  `id`        bigint unsigned NOT NULL AUTO_INCREMENT COMMENT '申请记录编号',
  `from_uid`  int NOT NULL COMMENT '发起申请的账号 UID',
  `to_uid`    int NOT NULL COMMENT '接收申请的账号 UID',
  `status`    tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 待处理，1 已通过，2 已拒绝',
  `descs`     varchar(255) NOT NULL DEFAULT '' COMMENT '发给对方的申请留言',
  `back_name` varchar(64)  NOT NULL DEFAULT '' COMMENT '申请方预设的好友备注，通过后写入申请方的关系行',
  `tags`      varchar(512) NOT NULL DEFAULT '[]' COMMENT '申请方预设的好友标签，保存为 JSON 数组文本',
  PRIMARY KEY (`id`),
  UNIQUE KEY `uk_apply_pair` (`from_uid`, `to_uid`),
  KEY `idx_apply_to` (`to_uid`, `id`),
  KEY `idx_apply_from` (`from_uid`, `id`)
) ENGINE=InnoDB AUTO_INCREMENT=4 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='好友申请及处理状态';

-- 单聊与群聊会话
CREATE TABLE `conversation` (
  `thread_id`       bigint unsigned NOT NULL AUTO_INCREMENT COMMENT '会话 ID，单聊和群聊共用',
  `thread_type`     tinyint unsigned NOT NULL DEFAULT 1 COMMENT '1 单聊，2 群聊',
  `dm_key`          varchar(32) DEFAULT NULL COMMENT '单聊去重键，格式为小 UID:大 UID；群聊为 NULL',
  `name`            varchar(64) NOT NULL DEFAULT '' COMMENT '群聊名称，单聊标题使用对端资料',
  `owner_id`        int NOT NULL DEFAULT 0 COMMENT '群主 UID，单聊为 0',
  `icon`            varchar(255) NOT NULL DEFAULT '' COMMENT '群头像资源名，单聊为空',
  `icon_owner`      int NOT NULL DEFAULT 0 COMMENT '群头像上传者 UID，用于定位资源目录',
  `state`           tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 正常，1 已解散',
  `notice`          varchar(500) NOT NULL DEFAULT '' COMMENT '群公告',
  `change_revision` bigint unsigned NOT NULL DEFAULT 0 COMMENT '会话内最新消息变更序号，供客户端增量同步',
  `last_message_id` bigint unsigned NOT NULL DEFAULT 0 COMMENT '会话最新消息号，未发送消息时为 0',
  `last_message_at` timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP COMMENT '会话最近活动时间，供会话列表排序',
  `created_at`      timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP COMMENT '会话创建时间',
  PRIMARY KEY (`thread_id`),
  UNIQUE KEY `uk_conversation_dm` (`dm_key`),
  KEY `idx_conversation_owner` (`owner_id`, `state`),
  KEY `idx_conversation_icon` (`icon_owner`, `icon`),
  KEY `idx_conversation_last` (`state`, `last_message_at`, `thread_id`)
) ENGINE=InnoDB AUTO_INCREMENT=5 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='单聊与群聊会话';

-- 会话成员与个人设置
CREATE TABLE `conversation_member` (
  `thread_id`            bigint unsigned NOT NULL COMMENT '成员所在的会话 ID',
  `uid`                  int NOT NULL COMMENT '成员账号 UID',
  `role`                 tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 成员，1 管理员，2 群主',
  `nickname`             varchar(32) NOT NULL DEFAULT '' COMMENT '成员在此群的昵称，为空时使用账号资料',
  `muted`                tinyint unsigned NOT NULL DEFAULT 0 COMMENT '是否开启会话免打扰',
  `last_read_message_id` bigint unsigned NOT NULL DEFAULT 0 COMMENT '该成员已读到的最大消息号，0 表示尚未上报',
  `joined_at`            timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP COMMENT '成员加入此会话的时间',
  PRIMARY KEY (`thread_id`, `uid`),
  KEY `idx_member_uid` (`uid`, `thread_id`),
  CONSTRAINT `fk_member_conversation` FOREIGN KEY (`thread_id`)
    REFERENCES `conversation` (`thread_id`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='会话成员与个人设置';

-- 在线聊天消息
CREATE TABLE `chat_message` (
  `message_id`    bigint unsigned NOT NULL AUTO_INCREMENT COMMENT '服务端消息号，用于定位和排序',
  `thread_id`     bigint unsigned NOT NULL COMMENT '消息所属会话',
  `sender_id`     int NOT NULL COMMENT '发送者 UID',
  `recv_id`       int NOT NULL DEFAULT 0 COMMENT '单聊接收者 UID，群消息为 0',
  `change_seq`    bigint unsigned NOT NULL DEFAULT 0 COMMENT '消息最近一次变更序号，用于同步撤回和附件就绪状态',
  `client_msg_id` varchar(64) NOT NULL DEFAULT '' COMMENT '客户端或系统提供的消息标识，用于重发去重',
  `content`       text NOT NULL COMMENT '消息内容，存储格式由 msg_type 决定',
  `created_at`    timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP COMMENT '消息入库时间',
  `state`         tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 正常，1 已撤回',
  `upload_state`  tinyint unsigned NOT NULL DEFAULT 1 COMMENT '0 资源未上传，1 已就绪',
  `msg_type`      tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 文本，1 图片，2 视频，3 文件，4 群系统，7 合并转发',
  `mentions`      varchar(2048) NOT NULL DEFAULT '' COMMENT '被提及成员的 UID 列表，以逗号分隔',
  PRIMARY KEY (`message_id`),
  UNIQUE KEY `uk_chat_client_msg` (`thread_id`, `sender_id`, `client_msg_id`),
  KEY `idx_chat_message_thread` (`thread_id`, `message_id`),
  KEY `idx_chat_changes` (`thread_id`, `change_seq`),
  KEY `idx_chat_created` (`created_at`, `message_id`),
  KEY `idx_chat_sender_resource` (`sender_id`, `msg_type`),
  CONSTRAINT `fk_message_conversation` FOREIGN KEY (`thread_id`)
    REFERENCES `conversation` (`thread_id`) ON DELETE CASCADE
) ENGINE=InnoDB AUTO_INCREMENT=16 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='在线聊天消息';

-- 归档聊天消息
CREATE TABLE `chat_message_archive` (
  `message_id`    bigint unsigned NOT NULL COMMENT '服务端消息号，用于定位和排序',
  `thread_id`     bigint unsigned NOT NULL COMMENT '消息所属会话',
  `sender_id`     int NOT NULL COMMENT '发送者 UID',
  `recv_id`       int NOT NULL DEFAULT 0 COMMENT '单聊接收者 UID，群消息为 0',
  `client_msg_id` varchar(64) NOT NULL DEFAULT '' COMMENT '客户端或系统提供的消息标识，用于重发去重',
  `content`       text NOT NULL COMMENT '消息内容，存储格式由 msg_type 决定',
  `created_at`    timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP COMMENT '消息入库时间',
  `state`         tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 正常，1 已撤回',
  `upload_state`  tinyint unsigned NOT NULL DEFAULT 1 COMMENT '0 资源未上传，1 已就绪',
  `msg_type`      tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 文本，1 图片，2 视频，3 文件，4 群系统，7 合并转发',
  `mentions`      varchar(2048) NOT NULL DEFAULT '' COMMENT '被提及成员的 UID 列表，以逗号分隔',
  `archived_at`   timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP COMMENT '消息移入归档表的时间',
  PRIMARY KEY (`message_id`),
  KEY `idx_archive_thread` (`thread_id`, `message_id`),
  KEY `idx_archive_time` (`created_at`),
  KEY `idx_archive_sender_resource` (`sender_id`, `msg_type`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci
  COMMENT='归档聊天消息';

-- 快照数据
START TRANSACTION;

INSERT INTO `user`
  (`uid`, `name`, `email`, `pwd`, `nick`, `desc`, `sex`, `icon`, `deleted_at`)
VALUES
  (1001, '西故', '3099154616@qq.com',
    '$argon2id$v=19$m=262144,t=3,p=1$bD899q54K8vMwy+5fc7JKA$/jVJP8RyQj0mFzJqY/56T2F9f3SB74NSBm9Lxc0XoZ8', '',
    '', 0, '', NULL),
  (1002, '霄宫', 'yunjian920@163.com',
    '$argon2id$v=19$m=262144,t=3,p=1$o/CzQVrUYHFP1kQbYhSztw$7KdjCxJlu0I7uDrmqqIivmuBUfII15hYy66h3Q6H870', '', '', 0,
    '', NULL),
  (1003, 'test1', '123@123.com',
    '$argon2id$v=19$m=65536,t=2,p=1$tXdYqduAQZKxtsyo3ac+rQ$voCSwFb/G2QfrcmexfKS8KLxyTaDS3TWC3bmVmzy6WU', '', '', 0,
    '', NULL),
  (1004, 'test2', '456@456.com',
    '$argon2id$v=19$m=65536,t=2,p=1$gNlpRDd7H5TFIwsvI/uZVQ$sh+mt+qXh0xQ0fA5Ij1E75KRnWrUVl4MMlFihDbccUs', '2号测试账号', '',
    2, '', NULL),
  (1005, 'test3', '789@789.com',
    '$argon2id$v=19$m=65536,t=2,p=1$8B35hu43rJDUBr0yoqwExA$5HzrZBveaYnAXzXgcKc1d+lixv6vkbvVcWmxOi2F65Q', '',
    '你好，请多多指教', 1, '', NULL);

INSERT INTO `friend`
  (`self_id`, `friend_id`, `back`, `tags`)
VALUES
  (1003, 1004, '', '[]'),
  (1003, 1005, '备注名测试', '[]'),
  (1004, 1003, '', '[\"同事\"]'),
  (1004, 1005, '', '[]'),
  (1005, 1003, '', '[]'),
  (1005, 1004, '', '[\"朋友\"]');

INSERT INTO `friend_apply`
  (`id`, `from_uid`, `to_uid`, `status`, `descs`, `back_name`, `tags`)
VALUES
  (1, 1003, 1004, 1, '你好，我是test1', '', '[]'),
  (2, 1003, 1005, 1, '你好，我是test1', '', '[]'),
  (3, 1004, 1005, 1, '你好，我是test2', '', '[]');

INSERT INTO `conversation`
  (`thread_id`, `thread_type`, `dm_key`, `name`, `owner_id`, `icon`, `icon_owner`, `state`, `notice`,
    `change_revision`, `last_message_id`, `last_message_at`, `created_at`)
VALUES
  (1, 1, '1003:1004', '', 0, '', 0, 0, '', 0, 11, '2026-12-02 06:01:19', '2026-12-02 05:58:19'),
  (2, 1, '1003:1005', '', 0, '', 0, 0, '', 0, 12, '2026-12-02 06:01:27', '2026-12-02 05:58:58'),
  (3, 1, '1004:1005', '', 0, '', 0, 0, '', 0, 6, '2026-12-02 05:59:24', '2026-12-02 05:59:24'),
  (4, 2, NULL, '测试', 1003, '', 0, 0, '', 0, 15, '2026-12-02 06:03:21', '2026-12-02 06:00:19');

INSERT INTO `conversation_member`
  (`thread_id`, `uid`, `role`, `nickname`, `muted`, `last_read_message_id`, `joined_at`)
VALUES
  (1, 1003, 0, '', 0, 11, '2026-12-02 05:58:19'),
  (1, 1004, 0, '', 0, 11, '2026-12-02 05:58:19'),
  (2, 1003, 0, '', 0, 12, '2026-12-02 05:58:58'),
  (2, 1005, 0, '', 0, 12, '2026-12-02 05:58:58'),
  (3, 1004, 0, '', 0, 6, '2026-12-02 05:59:24'),
  (3, 1005, 0, '', 0, 6, '2026-12-02 05:59:24'),
  (4, 1003, 2, '', 0, 15, '2026-12-02 06:00:19'),
  (4, 1004, 0, '', 0, 15, '2026-12-02 06:00:19'),
  (4, 1005, 0, '', 0, 15, '2026-12-02 06:00:19');

INSERT INTO `chat_message`
  (`message_id`, `thread_id`, `sender_id`, `recv_id`, `change_seq`, `client_msg_id`, `content`, `created_at`, `state`,
    `upload_state`, `msg_type`, `mentions`)
VALUES
  (1, 1, 1003, 1004, 0, 'friend-welcome-1003-1004-1796191099', '你好，我是test1', '2026-12-02 05:58:19', 0, 1, 0, ''),
  (2, 1, 1004, 1003, 0, 'friend-welcome-1004-1003-1796191099', '好友验证通过了，随时可以找我聊天', '2026-12-02 05:58:19', 0, 1, 0, ''),
  (3, 2, 1003, 1005, 0, 'friend-welcome-1003-1005-1796191138', '你好，我是test1', '2026-12-02 05:58:58', 0, 1, 0, ''),
  (4, 2, 1005, 1003, 0, 'friend-welcome-1005-1003-1796191138', '好友验证通过了，随时可以找我聊天', '2026-12-02 05:58:58', 0, 1, 0, ''),
  (5, 3, 1004, 1005, 0, 'friend-welcome-1004-1005-1796191164', '你好，我是test2', '2026-12-02 05:59:24', 0, 1, 0, ''),
  (6, 3, 1005, 1004, 0, 'friend-welcome-1005-1004-1796191164', '好友验证通过了，随时可以找我聊天', '2026-12-02 05:59:24', 0, 1, 0, ''),
  (7, 4, 1003, 0, 0, 'sys_fc414701-4c47-48de-84a2-f48e8e0b56dd', 'test1 创建了群聊', '2026-12-02 06:00:19', 0, 1, 4, ''),
  (8, 4, 1003, 0, 0, 'sys_d9d66ed0-290f-420c-b6bc-59f2961ed75f', 'test1 修改群名为「测试」', '2026-12-02 06:00:28', 0, 1, 4,
    ''),
  (9, 2, 1003, 1005, 0, '{d067185e-8081-4763-8ef4-79cf4e023ee7}', '你好', '2026-12-02 06:01:06', 0, 1, 0, ''),
  (10, 1, 1004, 1003, 0, '{c41e29b9-4dd7-4c0f-b1c1-56fcdfc69cc9}', '你好', '2026-12-02 06:01:14', 0, 1, 0, ''),
  (11, 1, 1003, 1004, 0, '{5f346b92-f56b-4fa9-913c-a4ecd1ef289b}', '111', '2026-12-02 06:01:19', 0, 1, 0, ''),
  (12, 2, 1005, 1003, 0, '{1321720f-d754-4c9a-84e4-31e8d7cb349f}', '123', '2026-12-02 06:01:27', 0, 1, 0, ''),
  (13, 4, 1003, 0, 0, '{403891a8-b49d-4840-ad24-e580173a50fc}', '这个是测试账号的群聊', '2026-12-02 06:03:14', 0, 1, 0, ''),
  (14, 4, 1004, 0, 0, '{644682a4-563a-4212-a2bd-cd91ad885824}', '1', '2026-12-02 06:03:18', 0, 1, 0, ''),
  (15, 4, 1005, 0, 0, '{f12109cd-8b78-4f65-80d6-2967004003e5}', '2', '2026-12-02 06:03:21', 0, 1, 0, '');

COMMIT;
