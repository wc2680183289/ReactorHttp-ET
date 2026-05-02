#include "EventLoop.h"
#include <assert.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <vector>
#include "SelectDispatcher.h"
#include "PollDispatcher.h"
#include "EpollDispatcher.h"
#include "TcpConnection.h"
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

EventLoop::EventLoop() : EventLoop(string())
{
}

EventLoop::EventLoop(const string threadName)
{
    m_isQuit = true;    // 默认没有启动
    m_threadID = this_thread::get_id();
    m_threadName = threadName == string() ? "MainThread" : threadName;
    m_dispatcher = new EpollDispatcher(this);
    // map
    m_channelMap.clear();
    int ret = socketpair(AF_UNIX, SOCK_STREAM, 0, m_socketPair);
    if (ret == -1)
    {
        perror("socketpair");
        exit(0);
    }
    if (setNonBlock(m_socketPair[0]) == -1 || setNonBlock(m_socketPair[1]) == -1)
    {
        perror("setNonBlock socketpair");
        exit(0);
    }
#if 0
    // 指定规则: evLoop->socketPair[0] 发送数据, evLoop->socketPair[1] 接收数据
    Channel* channel = new Channel(m_socketPair[1], FDEvent::ReadEvent,
        readLocalMessage, nullptr, nullptr, this);
#else
    // 绑定 - bind
    auto obj = bind(&EventLoop::readMessage, this);
    Channel* channel = new Channel(m_socketPair[1], FDEvent::ReadEvent,
        obj, nullptr, nullptr, this);
#endif
    // channel 添加到任务队列
    addTask(channel, ElemType::ADD);

    // 创建空闲超时扫描的 timerfd
    m_timerFd = -1;
    m_timerChannel = nullptr;
    setupIdleTimer();
}

EventLoop::~EventLoop()
{
}

void EventLoop::setupIdleTimer()
{
    m_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (m_timerFd == -1)
    {
        perror("timerfd_create");
        return;
    }
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = kTimerInterval;      // 首次触发
    its.it_interval.tv_sec = kTimerInterval;   // 周期触发
    if (timerfd_settime(m_timerFd, 0, &its, nullptr) == -1)
    {
        perror("timerfd_settime");
        close(m_timerFd);
        m_timerFd = -1;
        return;
    }
    m_timerChannel = new Channel(m_timerFd, FDEvent::ReadEvent,
        handleTimerRead, nullptr, nullptr, this);
    addTask(m_timerChannel, ElemType::ADD);
}

int EventLoop::run()
{
    m_isQuit = false;
    // 比较线程ID是否正常
    if (m_threadID != this_thread::get_id())
    {
        return -1;
    }
    // 循环进行事件处理
    while (!m_isQuit)
    {
        m_dispatcher->dispatch();    // 超时时长 2s
        processTaskQ();
    }
    return 0;
}

int EventLoop::eventActive(int fd, int event)
{
    if (fd < 0)
    {
        return -1;
    }
    // 取出channel
    Channel* channel = m_channelMap[fd];
    assert(channel->getSocket() == fd);
    if (event & (int)FDEvent::ReadEvent && channel->readCallback)
    {
        channel->readCallback(const_cast<void*>(channel->getArg()));
    }
    if (event & (int)FDEvent::WriteEvent && channel->writeCallback)
    {
        channel->writeCallback(const_cast<void*>(channel->getArg()));
    }
    return 0;
}

int EventLoop::addTask(Channel* channel, ElemType type)
{
    // 加锁, 保护共享资源
    m_mutex.lock();
    // 创建新节点
    ChannelElement* node = new ChannelElement;
    node->channel = channel;
    node->type = type;
    m_taskQ.push(node);
    m_mutex.unlock();
    // 处理节点
    /*
    * 细节:
    *   1. 对于链表节点的添加: 可能是当前线程也可能是其他线程(主线程)
    *       1). 修改fd的事件, 当前子线程发起, 当前子线程处理
    *       2). 添加新的fd, 添加任务节点的操作是由主线程发起的
    *   2. 不能让主线程处理任务队列, 需要由当前的子线程取处理
    */
    if (m_threadID == this_thread::get_id())
    {
        // 当前子线程(基于子线程的角度分析)
        processTaskQ();
    }
    else
    {
        // 主线程 -- 告诉子线程处理任务队列中的任务
        // 1. 子线程在工作 2. 子线程被阻塞了:select, poll, epoll
        taskWakeup();
    }
    return 0;
}

int EventLoop::processTaskQ()
{
    // 取出头结点
    while (!m_taskQ.empty())
    {
        m_mutex.lock();
        ChannelElement* node = m_taskQ.front();
        m_taskQ.pop();  // 删除节点
        m_mutex.unlock();
        Channel* channel = node->channel;
        if (node->type == ElemType::ADD)
        {
            // 添加
            add(channel);
        }
        else if (node->type == ElemType::DELETE)
        {
            // 删除
            remove(channel);
        }
        else if (node->type == ElemType::MODIFY)
        {
            // 修改
            modify(channel);
        }
        delete node;
    }
    return 0;
}

int EventLoop::add(Channel* channel)
{
    int fd = channel->getSocket();
    // 找到fd对应的数组元素位置, 并存储
    if (m_channelMap.find(fd) == m_channelMap.end())
    {
        m_channelMap.insert(make_pair(fd, channel));
        m_dispatcher->setChannel(channel);
        int ret = m_dispatcher->add();
        return ret;
    }
    return -1;
}

int EventLoop::remove(Channel* channel)
{
    int fd = channel->getSocket();
    if (m_channelMap.find(fd) == m_channelMap.end())
    {
        return -1;
    }
    m_dispatcher->setChannel(channel);
    int ret = m_dispatcher->remove();
    return ret;
}

int EventLoop::modify(Channel* channel)
{
    int fd = channel->getSocket();
    if (m_channelMap.find(fd) == m_channelMap.end())
    {
        return -1;
    }
    m_dispatcher->setChannel(channel);
    int ret = m_dispatcher->modify();
    return ret;
}

int EventLoop::readLocalMessage(void* arg)
{
    EventLoop* evLoop = static_cast<EventLoop*>(arg);
    char buf[256];
    while (1)
    {
        int ret = read(evLoop->m_socketPair[1], buf, sizeof(buf));
        if (ret > 0)
        {
            continue;
        }
        if (ret == 0)
        {
            break;
        }
        if (errno == EINTR)
        {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK)
        {
            break;
        }
        break;
    }
    return 0;
}

void EventLoop::taskWakeup()
{
    const char* msg = "我是要成为海贼王的男人!!!";
    int ret = write(m_socketPair[0], msg, strlen(msg));
    if (ret == -1 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
    {
        perror("taskWakeup write");
    }
}

int EventLoop::freeChannel(Channel* channel)
{
    // 删除 channel 和 fd 的对应关系
    auto it = m_channelMap.find(channel->getSocket());
    if (it != m_channelMap.end())
    {
        m_channelMap.erase(it);
        close(channel->getSocket());
        delete channel;
    }
    return 0;
}

int EventLoop::readMessage()
{
    char buf[256];
    while (1)
    {
        int ret = read(m_socketPair[1], buf, sizeof(buf));
        if (ret > 0)
        {
            continue;
        }
        if (ret == 0)
        {
            break;
        }
        if (errno == EINTR)
        {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK)
        {
            break;
        }
        break;
    }
    return 0;
}

int EventLoop::handleTimerRead(void* arg)
{
    EventLoop* loop = static_cast<EventLoop*>(arg);
    if (loop == nullptr)
    {
        return -1;
    }
    // 必须读掉 timerfd 的计数值, 否则会一直有读事件
    uint64_t exp = 0;
    while (true)
    {
        ssize_t n = read(loop->m_timerFd, &exp, sizeof(exp));
        if (n == sizeof(exp))
        {
            continue;
        }
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        break;
    }
    loop->checkIdleConnections();
    return 0;
}

void EventLoop::registerConnection(TcpConnection* conn)
{
    if (conn == nullptr)
    {
        return;
    }
    int fd = conn->getSocket();
    if (fd < 0)
    {
        return;
    }
    lock_guard<mutex> lk(m_connsMutex);
    m_conns[fd] = conn;
}

void EventLoop::unregisterConnection(int fd)
{
    if (fd < 0)
    {
        return;
    }
    lock_guard<mutex> lk(m_connsMutex);
    m_conns.erase(fd);
}

void EventLoop::checkIdleConnections()
{
    time_t now = time(nullptr);
    std::vector<TcpConnection*> idleConns;
    {
        lock_guard<mutex> lk(m_connsMutex);
        for (auto& kv : m_conns)
        {
            TcpConnection* conn = kv.second;
            if (conn == nullptr)
            {
                continue;
            }
            if (now - conn->getLastActive() >= kIdleSeconds)
            {
                idleConns.push_back(conn);
            }
        }
    }
    // 在锁外执行关闭, 避免在析构中回调 unregisterConnection 时重入获锁
    for (TcpConnection* conn : idleConns)
    {
        Debug("空闲超时, 主动关闭连接: %s", conn->getName().c_str());
        conn->closeConnection();
    }
}
