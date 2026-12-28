package signal

import (
	"strings"
	"testing"
	"time"
)

func TestDisplayInviteLimiter(t *testing.T) {
	var limiter displayInviteLimiter
	start := time.Unix(1700000000, 0)
	a, b := strings.Repeat("ab", 32), strings.Repeat("cd", 32)
	for _, tc := range []struct {
		after       time.Duration
		from, nonce string
		want        bool
	}{
		{0, "123456789", a, true},
		{0, "987654321", a, true},
		{999 * time.Millisecond, "123456789", b, false},
		{time.Second, "123456789", a, false},
		{time.Second, "123456789", b, true},
		{35 * time.Second, "123456789", strings.ToUpper(a), false},
		{36 * time.Second, "123456789", a, true},
	} {
		if got := limiter.allow(tc.from, tc.nonce, start.Add(tc.after)); got != tc.want {
			t.Errorf("after %v from %s nonce %s: got %t, want %t", tc.after, tc.from, tc.nonce, got, tc.want)
		}
	}
}

func TestDisplayInviteFresh(t *testing.T) {
	const now = 1700000000
	for offset, want := range map[int64]bool{-31: false, -30: true, 0: true, 5: true, 6: false} {
		if got := displayInviteFresh(now+offset, now); got != want {
			t.Errorf("offset %ds: got %t, want %t", offset, got, want)
		}
	}
}
