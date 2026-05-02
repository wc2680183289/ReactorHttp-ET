#include "TcpConnection.h"
#include "HttpRequest.h"
#include <stdlib.h>
#include <stdio.h>
#include <fcntl.h>
#include <errno.h>
#include "Log.h"

namespace
{
int setNonBlock(int fd)
{
    int flag = fcntl(fd, F_GETFL);
    if (flag == -1)
    {
        return -1;
    }
    return fcntl(fd, F_SETFL, flag | O_NONBLOCK);
}
}

int TcpConnection::processRead(void* arg)
{
    TcpConnection* conn = static_cast<TcpConnection*>(arg);
    // 更新活跃时间 (任何 IO 动作都视为活跃)
    conn->updateLastActive();

    // 接收数据
    int socket = conn->m_channel->getSocket();
    int count = conn->m_readBuf->socketRead(socket);
    if (count == -2)
    {
        conn->m_evLoop->addTask(conn->m_channel, ElemType::DELETE);
        return 0;
    }
    if (count == -1)
    {
        conn->m_evLoop->addTask(conn->m_channel, ElemType::DELETE);
        return -1;
    }
    if (count == 0)
    {
        // 对端关闭
        conn->m_evLoop->addTask(conn->m_channel, ElemType::DELETE);
        return 0;
    }
    Debug("接收到的http请求数据: %s", conn->m_readBuf->data());

    // 支持长连接与请求流水线: 循环解析, 直到缓冲区不够一个完整请求
    bool parseFailed = false;
    while (conn->m_readBuf->readableSize() > 0)
    {
        bool keepAlive = false;
        bool done = conn->m_request->parseHttpRequest(
            conn->m_readBuf, conn->m_response,
            conn->m_writeBuf, socket, keepAlive);
        if (!done)
        {
            // 数据不完整, 下一次读事件继续
            // 注意不要 reset, 需要保持已解析的状态
            break;
        }
        conn->m_keepAlive = keepAlive;
        // 一个请求处理完成, 重置以便复用 (长连接的下一条请求)
        conn->m_request->reset();
        conn->m_response->reset();
        if (!keepAlive)
        {
            break;
        }
    }
    // 若解析流程中状态处于中间态 (done=false), 会在下一次读事件继续, 此时不走关闭分支
    (void)parseFailed;

    if (conn->m_writeBuf->readableSize() > 0)
    {
        conn->m_channel->writeEventEnable(true);
        conn->m_evLoop->addTask(conn->m_channel, ElemType::MODIFY);
    }
    else
    {
        // 数据已经通过 sendData 同步写完:
        //   - 如果是短连接, 关闭
        //   - 如果是长连接, 保持打开等待下一条请求
        if (!conn->m_keepAlive)
        {
            conn->m_evLoop->addTask(conn->m_channel, ElemType::DELETE);
        }
    }
    return 0;
}

int TcpConnection::processWrite(void* arg)
{
    Debug("开始发送数据了(基于写事件发送)....");
    TcpConnection* conn = static_cast<TcpConnection*>(arg);
    conn->updateLastActive();
    // 发送数据
    int count = conn->m_writeBuf->sendData(conn->m_channel->getSocket());
    if (count == -1)
    {
        conn->m_evLoop->addTask(conn->m_channel, ElemType::DELETE);
        return -1;
    }
    if (count > 0)
    {
        // 判断数据是否被全部发送出去了
        if (conn->m_writeBuf->readableSize() == 0)
        {
            // 1. 不再检测写事件 -- 修改channel中保存的事件
            conn->m_channel->writeEventEnable(false);
            // 2. 修改dispatcher检测的集合 -- 添加任务节点
            conn->m_evLoop->addTask(conn->m_channel, ElemType::MODIFY);
            // 3. 短连接直接关闭; 长连接保持, 等待下一条请求
            if (!conn->m_keepAlive)
            {
                conn->m_evLoop->addTask(conn->m_channel, ElemType::DELETE);
            }
        }
    }
    return 0;
}

int TcpConnection::destroy(void* arg)
{
    TcpConnection* conn = static_cast<TcpConnection*>(arg);
    if (conn != nullptr)
    {
        delete conn;
    }
    return 0;
}

void TcpConnection::closeConnection()
{
    if (m_channel && m_evLoop)
    {
        m_evLoop->addTask(m_channel, ElemType::DELETE);
    }
}

TcpConnection::TcpConnection(int fd, EventLoop* evloop)
{
    m_evLoop = evloop;
    m_readBuf = new Buffer(10240);
    m_writeBuf = new Buffer(10240);
    // http
    m_request = new HttpRequest;
    m_response = new HttpResponse;
    m_name = "Connection-" + to_string(fd);
    m_keepAlive = false;
    m_lastActive = time(nullptr);
    if (setNonBlock(fd) == -1)
    {
        perror("setNonBlock");
    }
    m_channel = new Channel(fd, FDEvent::ReadEvent, processRead, processWrite, destroy, this);
    // 先加入事件循环的连接注册表, 再提交 ADD 任务
    if (m_evLoop)
    {
        m_evLoop->registerConnection(this);
    }
    evloop->addTask(m_channel, ElemType::ADD);
}

TcpConnection::~TcpConnection()
{
    // 先从 EventLoop 的连接注册表中移除, 避免定时器扫描到悬挂指针
    int fd = m_channel ? m_channel->getSocket() : -1;
    if (m_evLoop)
    {
        m_evLoop->unregisterConnection(fd);
    }

    if (m_readBuf && m_readBuf->readableSize() == 0 &&
        m_writeBuf && m_writeBuf->readableSize() == 0)
    {
        delete m_readBuf;
        delete m_writeBuf;
        delete m_request;
        delete m_response;
        m_evLoop->freeChannel(m_channel);
    }
    Debug("连接断开, 释放资源, gameover, connName: %s", m_name);
}
