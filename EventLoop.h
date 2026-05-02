#pragma once
#include "Dispatcher.h"
#include "Channel.h"
#include <thread>
#include <queue>
#include <map>
#include <mutex>
#include <ctime>
using namespace std;

class TcpConnection;

// 处理该节点中的channel的方式
enum class ElemType:char{ADD, DELETE, MODIFY};
// 定义任务队列的节点
struct ChannelElement
{
    ElemType type;   // 如何处理该节点中的channel
    Channel* channel;
};
class Dispatcher;

class EventLoop
{
public:
    EventLoop();
    EventLoop(const string threadName);
    ~EventLoop();
    // 启动反应堆模型
    int run();
    // 处理别激活的文件fd
    int eventActive(int fd, int event);
    // 添加任务到任务队列
    int addTask(struct Channel* channel, ElemType type);
    // 处理任务队列中的任务
    int processTaskQ();
    // 处理dispatcher中的节点
    int add(Channel* channel);
    int remove(Channel* channel);
    int modify(Channel* channel);
    // 释放channel
    int freeChannel(Channel* channel);
    int readMessage();
    // 连接注册表管理 (用于空闲连接超时扫描)
    void registerConnection(TcpConnection* conn);
    void unregisterConnection(int fd);
    // 返回线程ID
    inline thread::id getThreadID()
    {
        return m_threadID;
    }
    inline string getThreadName()
    {
        return m_threadName;
    }
    static int readLocalMessage(void* arg);
    // timerfd 读事件回调
    static int handleTimerRead(void* arg);

private:
    void taskWakeup();
    // 创建 timerfd 并将其挂载到事件循环
    void setupIdleTimer();
    // 扫描并关闭空闲超时的连接
    void checkIdleConnections();

private:
    bool m_isQuit;
    // 该指针指向子类的实例 epoll, poll, select
    Dispatcher* m_dispatcher;
    // 任务队列
    queue<ChannelElement*> m_taskQ;
    // map
    map<int, Channel*> m_channelMap;
    // 线程id, name, mutex
    thread::id m_threadID;
    string m_threadName;
    mutex m_mutex;
    int m_socketPair[2];  // 存储本地通信的fd 通过socketpair 初始化

    // 空闲连接超时断开 - timerfd + 连接注册表
    int m_timerFd;
    Channel* m_timerChannel;
    map<int, TcpConnection*> m_conns;
    mutex m_connsMutex;
    static constexpr int kIdleSeconds = 30;     // 空闲超时阈值 (秒)
    static constexpr int kTimerInterval = 5;    // 定时器扫描间隔 (秒)
};


