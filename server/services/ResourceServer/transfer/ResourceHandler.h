#pragma once
//资源服务器协议处理：上传、续传同步与下载
//

#include "transport/CSession.h"

#include <memory>
#include <string>

//上传、查询进度和下载是三个不同的协议入口。调用方只传完整的帧体和当前连接。

namespace resource {
void HandleUpload(
    std::shared_ptr<CSession> session, const std::string& data, bool avatar); //上传一片
void HandleSync(std::shared_ptr<CSession> session, const std::string& data); //查询已落盘进度
void HandleDownload(std::shared_ptr<CSession> session, const std::string& data); //下载一片
}
