package signal

import (
	"sync"
	"time"
)

// AuthRateLimiter throttles repeated failed password attempts per (remoteIP, targetHostID).
type AuthRateLimiter struct {
	mu          sync.Mutex
	maxFailures int
	window      time.Duration
	blockDur    time.Duration
	entries     map[string]*rateEntry
}

type rateEntry struct {
	failures  []time.Time
	blockedTo time.Time
}

func NewAuthRateLimiter(maxFailures int, window, blockDur time.Duration) *AuthRateLimiter {
	if maxFailures <= 0 {
		maxFailures = 8
	}
	if window <= 0 {
		window = 60 * time.Second
	}
	if blockDur <= 0 {
		blockDur = 30 * time.Second
	}
	return &AuthRateLimiter{
		maxFailures: maxFailures,
		window:      window,
		blockDur:    blockDur,
		entries:     make(map[string]*rateEntry),
	}
}

// Check returns (allowed, retryAfterSeconds).
func (l *AuthRateLimiter) Check(key string, now time.Time) (bool, int) {
	l.mu.Lock()
	defer l.mu.Unlock()
	e, ok := l.entries[key]
	if !ok {
		return true, 0
	}
	if now.Before(e.blockedTo) {
		sec := int(e.blockedTo.Sub(now).Seconds())
		if sec < 1 {
			sec = 1
		}
		return false, sec
	}
	return true, 0
}

// RecordFailure records a failed auth attempt and returns retryAfterSeconds if now blocked.
func (l *AuthRateLimiter) RecordFailure(key string, now time.Time) int {
	l.mu.Lock()
	defer l.mu.Unlock()
	e, ok := l.entries[key]
	if !ok {
		e = &rateEntry{}
		l.entries[key] = e
	}
	cutoff := now.Add(-l.window)
	kept := e.failures[:0]
	for _, t := range e.failures {
		if t.After(cutoff) {
			kept = append(kept, t)
		}
	}
	kept = append(kept, now)
	e.failures = kept
	if len(e.failures) >= l.maxFailures {
		e.blockedTo = now.Add(l.blockDur)
		e.failures = nil
		sec := int(l.blockDur.Seconds())
		if sec < 1 {
			sec = 1
		}
		return sec
	}
	return 0
}

// Reset clears failure history on successful auth.
func (l *AuthRateLimiter) Reset(key string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.entries, key)
}
