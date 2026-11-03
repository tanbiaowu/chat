-- =============================================================
-- 通话记录表（P0）
-- 用法：
--   mysql -uroot -p123456 llfc < call_record.sql
--   或者放到 docker/mysql/init 下，仅在首次初始化数据卷时自动执行
-- =============================================================

CREATE TABLE IF NOT EXISTS `call_record` (
  `id`          BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  `call_id`     VARCHAR(64)     NOT NULL COMMENT '服务端生成的呼叫 ID',
  `from_uid`    INT             NOT NULL,
  `to_uid`      INT             NOT NULL,
  `mode`        TINYINT         NOT NULL DEFAULT 1 COMMENT '1语音 2视频',
  `state`       TINYINT         NOT NULL DEFAULT 0 COMMENT '0邀请中 1通话中 2已结束',
  `end_reason`  TINYINT         NOT NULL DEFAULT 0 COMMENT '0未结束 1主叫挂断 2被叫挂断 3拒接 4超时 5忙线 6取消 7断线 8异常',
  `thread_id`   BIGINT          NOT NULL DEFAULT 0,
  `create_time` DATETIME        NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `answer_time` DATETIME        NULL,
  `end_time`    DATETIME        NULL,
  `duration`    INT             NOT NULL DEFAULT 0 COMMENT '秒',
  PRIMARY KEY (`id`),
  UNIQUE KEY `uk_call_id` (`call_id`),
  KEY `idx_from` (`from_uid`, `create_time`),
  KEY `idx_to`   (`to_uid`, `create_time`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='通话记录';
