package signal

import (
	"context"
	"log"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"sync/atomic"
	"time"
)

// Gateways sometimes provide working NAT66 but suppress AAAA answers on the
// LAN. Resolve only operator-configured STUN names, outside all session paths.
// No client input, account identifier or TURN credential goes to this worker.
type stun6Cache struct {
	current atomic.Pointer[stun6Snapshot]
}

type stun6Snapshot struct {
	endpoints []string
	expires   time.Time
}

func (c *stun6Cache) urls(now time.Time) []string {
	s := c.current.Load()
	if s == nil || !now.Before(s.expires) {
		return nil
	}
	return s.endpoints
}

type lookupIP func(context.Context, string, string) ([]netip.Addr, error)

func resolveSTUN6(ctx context.Context, urls []string, lookup lookupIP) []string {
	public := netip.MustParsePrefix("2000::/3")
	documentation := netip.MustParsePrefix("2001:db8::/32")
	documentation2 := netip.MustParsePrefix("3fff::/20")
	var endpoints []string
	seen := make(map[netip.AddrPort]bool)
	for _, u := range urls[:min(len(urls), 8)] {
		hostPort, ok := strings.CutPrefix(strings.TrimSpace(u), "stun:")
		if !ok || ctx.Err() != nil || len(endpoints) == 2 || len(hostPort) > 255 {
			continue
		}
		host, port, err := net.SplitHostPort(hostPort)
		if err != nil || host == "" || strings.ContainsAny(host, "/?#@% \t\r\n") {
			continue
		}
		n, err := strconv.ParseUint(port, 10, 16)
		if err != nil || n == 0 {
			continue
		}
		query, cancel := context.WithTimeout(ctx, 1200*time.Millisecond)
		addrs, err := lookup(query, "ip6", host)
		cancel()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			if !public.Contains(a) || documentation.Contains(a) || documentation2.Contains(a) || a.Zone() != "" {
				continue
			}
			ap := netip.AddrPortFrom(a, uint16(n))
			if !seen[ap] {
				endpoints = append(endpoints, "stun:"+ap.String())
				seen[ap] = true
			}
			break
		}
	}
	return endpoints
}

// RefreshIPv6STUN is run by the server for its lifetime. On DNS failure a
// bounded, still-valid snapshot can be used. Normal ICE never waits for DNS.
func (h *Hub) RefreshIPv6STUN(ctx context.Context) {
	urls := h.cfg.IPv6StunURLs
	if len(urls) == 0 {
		return
	}
	for ctx.Err() == nil {
		query, cancel := context.WithTimeout(ctx, 4*time.Second)
		resolved := resolveSTUN6(query, urls, net.DefaultResolver.LookupNetIP)
		cancel()
		delay := 5 * time.Minute
		now := time.Now()
		if len(resolved) > 0 {
			if len(h.stun6.urls(now)) != len(resolved) {
				log.Printf("IPv6 STUN discovery ready: %d endpoints", len(resolved))
			}
			h.stun6.current.Store(&stun6Snapshot{resolved, now.Add(15 * time.Minute)})
		} else {
			delay = time.Minute
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(delay):
		}
	}
}
