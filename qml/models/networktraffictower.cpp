// Copyright (c) 2023-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/networktraffictower.h>

#include <interfaces/node.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

namespace {
constexpr int MAX_SAMPLES{86400};
constexpr int DEFAULT_FILTER_WINDOW_SIZE{30};

quint64 NonNegativeTotal(int64_t total)
{
    return total > 0 ? static_cast<quint64>(total) : 0;
}

float RateDelta(quint64 current, quint64 previous)
{
    return current >= previous ? static_cast<float>(current - previous) : 0.0f;
}
} // namespace

struct NetworkTrafficTower::TrafficSnapshot {
    quint64 generation{0};
    quint64 total_bytes_received{0};
    quint64 total_bytes_sent{0};
    float max_received_rate_bps{0.0f};
    float max_sent_rate_bps{0.0f};
    QQueue<float> received_rate_list;
    QQueue<float> sent_rate_list;
};

struct NetworkTrafficTower::SamplerState {
    bool active{false};
    bool has_baseline{false};
    bool smoothed_history_valid{false};
    quint64 generation{0};
    quint64 previous_total_bytes_received{0};
    quint64 previous_total_bytes_sent{0};
    quint64 total_bytes_received{0};
    quint64 total_bytes_sent{0};
    int filter_window_size{DEFAULT_FILTER_WINDOW_SIZE};
    float max_received_rate_bps{0.0f};
    float max_sent_rate_bps{0.0f};
    QQueue<float> received_rate_list;
    QQueue<float> smoothed_received_rate_list;
    QQueue<float> sent_rate_list;
    QQueue<float> smoothed_sent_rate_list;

    float currentMovingAverage(const QQueue<float>& rates) const
    {
        const qsizetype count{std::min<qsizetype>(rates.size(), filter_window_size)};
        if (count == 0) return 0.0f;

        double sum{0.0};
        for (qsizetype i = 0; i < count; ++i) {
            sum += rates.at(i);
        }
        return static_cast<float>(sum / count);
    }

    QQueue<float> calculateSmoothedHistory(const QQueue<float>& rates) const
    {
        QQueue<float> smoothed;
        if (rates.isEmpty()) return smoothed;

        smoothed.reserve(rates.size());
        const qsizetype window_size{std::min<qsizetype>(rates.size(), filter_window_size)};
        double window_sum{0.0};
        for (qsizetype i = 0; i < window_size; ++i) {
            window_sum += rates.at(i);
        }

        for (qsizetype i = 0; i < rates.size(); ++i) {
            const qsizetype sample_count{std::min<qsizetype>(window_size, rates.size() - i)};
            smoothed.push_back(static_cast<float>(window_sum / sample_count));

            window_sum -= rates.at(i);
            const qsizetype incoming_index{i + window_size};
            if (incoming_index < rates.size()) {
                window_sum += rates.at(incoming_index);
            }
        }
        return smoothed;
    }

    float calculateMaxRate(const QQueue<float>& smoothed_rates) const
    {
        const qsizetype lookback{std::min<qsizetype>(smoothed_rates.size(), filter_window_size * 10)};
        float max_rate{0.0f};
        for (qsizetype i = 0; i < lookback; ++i) {
            max_rate = std::max(max_rate, smoothed_rates.at(i));
        }
        return max_rate;
    }

    QQueue<float> visibleHistory(const QQueue<float>& smoothed_rates) const
    {
        const qsizetype sample_count{std::min<qsizetype>(smoothed_rates.size(), filter_window_size * 10)};
        QQueue<float> visible_rates;
        visible_rates.reserve(sample_count);
        for (qsizetype i = 0; i < sample_count; ++i) {
            visible_rates.push_back(smoothed_rates.at(i));
        }
        return visible_rates;
    }

    void ensureSmoothedHistory()
    {
        if (smoothed_history_valid) return;
        smoothed_received_rate_list = calculateSmoothedHistory(received_rate_list);
        smoothed_sent_rate_list = calculateSmoothedHistory(sent_rate_list);
        max_received_rate_bps = calculateMaxRate(smoothed_received_rate_list);
        max_sent_rate_bps = calculateMaxRate(smoothed_sent_rate_list);
        smoothed_history_valid = true;
    }

    void appendSmoothedSample()
    {
        smoothed_received_rate_list.push_front(currentMovingAverage(received_rate_list));
        smoothed_sent_rate_list.push_front(currentMovingAverage(sent_rate_list));
        while (smoothed_received_rate_list.size() > received_rate_list.size()) {
            smoothed_received_rate_list.pop_back();
        }
        while (smoothed_sent_rate_list.size() > sent_rate_list.size()) {
            smoothed_sent_rate_list.pop_back();
        }
        max_received_rate_bps = calculateMaxRate(smoothed_received_rate_list);
        max_sent_rate_bps = calculateMaxRate(smoothed_sent_rate_list);
    }

    std::optional<TrafficSnapshot> buildSnapshot() const
    {
        if (!active) return std::nullopt;
        return TrafficSnapshot{
            generation,
            total_bytes_received,
            total_bytes_sent,
            max_received_rate_bps,
            max_sent_rate_bps,
            visibleHistory(smoothed_received_rate_list),
            visibleHistory(smoothed_sent_rate_list),
        };
    }

    std::optional<TrafficSnapshot> sample(interfaces::Node& node)
    {
        const quint64 total_received{NonNegativeTotal(node.getTotalBytesRecv())};
        const quint64 total_sent{NonNegativeTotal(node.getTotalBytesSent())};

        if (!has_baseline) {
            has_baseline = true;
            previous_total_bytes_received = total_received;
            previous_total_bytes_sent = total_sent;
            total_bytes_received = total_received;
            total_bytes_sent = total_sent;
            return buildSnapshot();
        }

        received_rate_list.push_front(RateDelta(total_received, previous_total_bytes_received));
        sent_rate_list.push_front(RateDelta(total_sent, previous_total_bytes_sent));
        previous_total_bytes_received = total_received;
        previous_total_bytes_sent = total_sent;
        total_bytes_received = total_received;
        total_bytes_sent = total_sent;

        while (received_rate_list.size() > MAX_SAMPLES) {
            received_rate_list.pop_back();
        }
        while (sent_rate_list.size() > MAX_SAMPLES) {
            sent_rate_list.pop_back();
        }

        if (!active) {
            smoothed_history_valid = false;
            return std::nullopt;
        }

        if (smoothed_history_valid) {
            appendSmoothedSample();
        } else {
            ensureSmoothedHistory();
        }
        return buildSnapshot();
    }
};

NetworkTrafficTower::NetworkTrafficTower(NodeSession& session, int sample_interval_ms)
    : m_session(session),
      m_strand(session.pool()),
      m_state(std::make_shared<SamplerState>()),
      m_drain_target(std::make_shared<std::atomic<NetworkTrafficTower*>>(this)),
      m_sample_task(m_strand, execution::SingleFlightPolicy::Coalesce)
{
    m_timer.setInterval(std::max(1, sample_interval_ms));
    connect(&m_timer, &QTimer::timeout, this, &NetworkTrafficTower::scheduleSample);
}

NetworkTrafficTower::~NetworkTrafficTower()
{
    m_drain_target->store(nullptr, std::memory_order_release);
    m_timer.stop();
    m_sample_task.stop();
    m_strand.close();
}

void NetworkTrafficTower::startSampling()
{
    if (m_stopping || m_sampling_started) return;
    m_sampling_started = true;
    scheduleSample();
    m_timer.start();
}

void NetworkTrafficTower::beginShutdown()
{
    if (m_stopping) return;
    m_stopping = true;
    m_timer.stop();
    m_sample_task.stop();
    m_strand.close();
    m_strand.whenDrained([target = m_drain_target] {
        guithread::PostToGui([target] {
            if (auto* self = target->load(std::memory_order_acquire)) {
                Q_EMIT self->drained();
            }
        });
    });
}

void NetworkTrafficTower::scheduleSample()
{
    if (m_stopping || !m_sampling_started) return;
    m_sample_task.run(
        [node = &m_session.unsafeNodeForStrand(), state = m_state] {
            return state->sample(*node);
        },
        [this](std::optional<TrafficSnapshot> snapshot) {
            if (snapshot) applySnapshot(std::move(*snapshot));
        });
}

void NetworkTrafficTower::applySnapshot(TrafficSnapshot snapshot)
{
    if (m_stopping || !m_active || snapshot.generation != m_activation_generation) return;

    if (m_total_bytes_received != snapshot.total_bytes_received) {
        m_total_bytes_received = snapshot.total_bytes_received;
        Q_EMIT totalBytesReceivedChanged();
    }
    if (m_total_bytes_sent != snapshot.total_bytes_sent) {
        m_total_bytes_sent = snapshot.total_bytes_sent;
        Q_EMIT totalBytesSentChanged();
    }
    if (m_max_received_rate_bps != snapshot.max_received_rate_bps) {
        m_max_received_rate_bps = snapshot.max_received_rate_bps;
        Q_EMIT maxReceivedRateBpsChanged();
    }
    if (m_max_sent_rate_bps != snapshot.max_sent_rate_bps) {
        m_max_sent_rate_bps = snapshot.max_sent_rate_bps;
        Q_EMIT maxSentRateBpsChanged();
    }

    m_received_rate_list = std::move(snapshot.received_rate_list);
    m_sent_rate_list = std::move(snapshot.sent_rate_list);
    Q_EMIT receivedRateListChanged();
    Q_EMIT sentRateListChanged();
}

void NetworkTrafficTower::setActive(bool active)
{
    if (m_stopping || m_active == active) return;

    m_active = active;
    ++m_activation_generation;
    Q_EMIT activeChanged();

    const quint64 generation = m_activation_generation;
    m_strand.post([state = m_state, target = m_drain_target, active, generation] {
        state->active = active;
        state->generation = generation;
        if (!active) {
            state->smoothed_history_valid = false;
            return;
        }
        state->ensureSmoothedHistory();
        if (auto snapshot = state->buildSnapshot()) {
            guithread::PostToGui([target, snapshot = std::move(*snapshot)]() mutable {
                if (auto* self = target->load(std::memory_order_acquire)) {
                    self->applySnapshot(std::move(snapshot));
                }
            });
        }
    });
}

void NetworkTrafficTower::updateFilterWindowSize(int new_size)
{
    if (m_stopping) return;
    m_strand.post([state = m_state, target = m_drain_target, new_size] {
        const int clamped_size{std::clamp(new_size, 1, MAX_SAMPLES)};
        if (state->filter_window_size == clamped_size) return;
        state->filter_window_size = clamped_size;
        state->smoothed_history_valid = false;
        if (state->active) {
            state->ensureSmoothedHistory();
            if (auto snapshot = state->buildSnapshot()) {
                guithread::PostToGui([target, snapshot = std::move(*snapshot)]() mutable {
                    if (auto* self = target->load(std::memory_order_acquire)) {
                        self->applySnapshot(std::move(snapshot));
                    }
                });
            }
        }
    });
}
