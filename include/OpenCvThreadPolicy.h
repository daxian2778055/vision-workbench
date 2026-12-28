#pragma once

/// WS-23：按活动流程数分配 OpenCV 线程预算。
///
/// 背景：OpenCV 的并行线程池是进程级全局的（cv::setNumThreads），没有按调用方分池的公开接口；
/// 内置 pthreads 后端同一时刻只服务一个并行任务（第二个并发 parallel_for_ 在调用线程串行执行），
/// 因此多流程同时跑时，持有线程池的流程会用满全部核心，其余流程线程只能串行抢核。
/// 策略：活动流程数 N 变化时，把 OpenCV 线程池设为 max(1, 逻辑核数 - (N - 1))——
/// 每个流程线程本身占 1 个线程，线程池拿剩下的，总线程数不超过逻辑核数；N=1 时保持默认全部核心。
namespace OpenCvThreadPolicy {

/// 逻辑核数（进程内固定，取 OpenCV 启动默认线程数，作为 N=1 时的默认值）。
int idealThreads();

/// 活动流程数为 activeFlows 时 OpenCV 线程池应设的线程数：
/// activeFlows <= 1 返回 idealThreads()；否则 max(1, idealThreads() - (activeFlows - 1))。
int poolThreadsFor(int activeFlows);

/// 当前活动流程数（已登记且未注销的 worker 线程数）。
int activeFlows();

/// 当前已应用到 OpenCV 的线程数（cv::getNumThreads()）。
int appliedThreads();

/// 登记一个开始运行的流程（执行器 worker 线程入口调用）；返回登记后的活动流程数。
int acquire();

/// 注销一个结束运行的流程（执行器 worker 线程退出调用）；返回注销后的活动流程数。
int release();

/// 作用域守卫：构造时登记一个活动流程，析构时注销（执行器 worker 线程入口用）。
struct ScopeGuard {
    ScopeGuard() { acquire(); }
    ~ScopeGuard() { release(); }
    ScopeGuard(const ScopeGuard &) = delete;
    ScopeGuard &operator=(const ScopeGuard &) = delete;
};

} // namespace OpenCvThreadPolicy
