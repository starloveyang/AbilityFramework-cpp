#pragma once
#include "util/make_uuid.hpp"
#include <hiredis/hiredis.h>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <regex>
#include <set>
#include <shared_mutex>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>

class RedisHelper {
public:
    RedisHelper();
    ~RedisHelper();
    // 不可复制
    RedisHelper(const RedisHelper&) = delete;
    RedisHelper(RedisHelper&& rv) noexcept
        : context(rv.context) {
        rv.context = nullptr;
    };
    RedisHelper& operator=(const RedisHelper&) = delete;
    RedisHelper& operator=(RedisHelper&& rv) noexcept {
        std::swap(context, rv.context);
        return *this;
    };
    /// 连接到redis
    /// @return  0 表示成功,否则表示失败
    int connect(const std::string& host, int port);
    void disconnect();
    int set(const std::string& key, const std::string& value);
    int sadd(const std::string& key, const std::string& value);
    void remove(const std::string& key);
    bool judge_key_exist(const std::string& key);
    std::string get(const std::string& key);

    // 获取redis中所有键
    std::vector<std::string> get_all_keys();
    // 获取redis中存储的能力id
    std::set<uuids::uuid> get_all_ability_id();
    // 获取redis中存储的设备id
    std::set<uuids::uuid> get_all_device_id();

    // 获取分布式锁，timeout_ms为锁过期的时间(ms)避免死锁
    bool acquire_lock(
        const std::string& lock_key, int timeout_ms, int max_retries, int retry_interval_ms
    );
    // 释放分布式锁
    void release_lock(const std::string& lock_key);

private:
    redisContext* context;
    // 多读单写锁
    mutable std::recursive_mutex mutex_;
};
