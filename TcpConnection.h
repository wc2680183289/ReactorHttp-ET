#pragma once
#include "EventLoop.h"
#include "Buffer.h"
#include "Channel.h"
#include "HttpRequest.h"
#include "HttpResponse.h"
#include <ctime>

//#define MSG_SEND_AUTO

class TcpConnection
{
public:
    TcpConnection(int fd, EventLoop* evloop);
    ~TcpConnection();

    static int processRead(void* arg);
    static int processWrite(void* arg);
    static int destroy(void* arg);

    // 返回当前连接持有的 fd, 供 EventLoop 做注册/超时管理
    inline int getSocket() const
    {
        return m_channel ? m_channel->getSocket() : -1;
    }
    inline time_t getLastActive() const
    {
        return m_lastActive;
    }
    inline const string& getName() const
    {
        return m_name;
    }
    // 更新最近活跃时间
    inline void updateLastActive()
    {
        m_lastActive = time(nullptr);
    }
    // 主动关闭连接 (通过事件循环安全地移除 channel)
    void closeConnection();

private:
    string m_name;
    EventLoop* m_evLoop;
    Channel* m_channel;
    Buffer* m_readBuf;
    Buffer* m_writeBuf;
    // http 协议
    HttpRequest* m_request;
    HttpResponse* m_response;
    // 长连接标记: 上一次请求处理完是否需要保持连接
    bool m_keepAlive;
    // 最近一次活跃时间 (收发数据瞬间)
    time_t m_lastActive;
};
