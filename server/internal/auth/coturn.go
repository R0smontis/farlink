package auth

import (
	"crypto/hmac"
	"crypto/sha1"
	"encoding/base64"
	"fmt"
	"net"
	"strconv"
	"strings"
	"time"

	"github.com/R0smontis/farlink/server/internal/config"
)

// IceServerEntry matches MiniRTC ice_server_config.h v1 schema.
type IceServerEntry struct {
	URLs       []string `json:"urls"`
	Username   string   `json:"username,omitempty"`
	Credential string   `json:"credential,omitempty"`
	ExpiresAt  int64    `json:"expires_at,omitempty"`
}

// IceConfig is the per-connection ICE v1 payload attached to user_join_transmission and offer.
type IceConfig struct {
	Version   int              `json:"version"`
	ID        string           `json:"id"`
	ExpiresAt int64            `json:"expires_at"`
	Servers   []IceServerEntry `json:"servers"`
}

// DefaultExtraStunURLs provides fast, geographically diverse public STUN endpoints
// used when the operator has not explicitly configured extra_stun_urls. At least
// two distinct STUN server IPs are required by MiniRTC to classify endpoint-independent
// vs destination-dependent (symmetric) NATs and activate UDP hole punching.
var DefaultExtraStunURLs = []string{
	"stun:stun.miwifi.com:3478",
	"stun:stun.chat.bilibili.com:3478",
	"stun:stun.hitv.com:3478",
	"stun:stun.cloudflare.com:3478",
}

// LegacyTurnConfig matches MiniRTC's pre-ice_config_version=1 turn payload.
type LegacyTurnConfig struct {
	Host      string `json:"host"`
	Port      int    `json:"port"`
	Username  string `json:"username"`
	Password  string `json:"password"`
	ExpiresAt int64  `json:"expires_at"`
}

func formatHostPort(host string, port int) string {
	h := strings.TrimSpace(host)
	h = strings.TrimPrefix(strings.TrimSuffix(h, "]"), "[")
	if port <= 0 {
		port = 3478
	}
	return net.JoinHostPort(h, strconv.Itoa(port))
}

// CoturnCredentials generates Coturn REST API HMAC-SHA1 ephemeral credentials.
func CoturnCredentials(secret, userTag string, ttlSec int, now time.Time) (username, credential string, expiresAt int64) {
	if ttlSec < 60 {
		ttlSec = 3600
	}
	expiresAt = now.Add(time.Duration(ttlSec) * time.Second).Unix()
	tag := strings.ReplaceAll(strings.TrimSpace(userTag), ":", "_")
	if tag == "" {
		tag = "farlink"
	}
	username = fmt.Sprintf("%d:%s", expiresAt, tag)
	mac := hmac.New(sha1.New, []byte(secret))
	mac.Write([]byte(username))
	credential = base64.StdEncoding.EncodeToString(mac.Sum(nil))
	return username, credential, expiresAt
}

// BuildIceConfig constructs a valid MiniRTC ICE v1 config plus optional legacy turn payload.
func BuildIceConfig(cfg config.Config, userTag string, now time.Time, mappedIPv6 ...string) (*IceConfig, *LegacyTurnConfig) {
	id, err := RandomHex(16)
	if err != nil {
		id = fmt.Sprintf("%032x", now.UnixNano())
	}
	ttl := cfg.TurnCredentialTTL
	if ttl < 60 {
		ttl = 3600
	}
	expiresAt := now.Add(time.Duration(ttl) * time.Second).Unix()

	servers := make([]IceServerEntry, 0)
	var stunURLs []string
	seenStun := make(map[string]struct{}, 8)
	appendStun := func(raw string) {
		u := strings.TrimSpace(raw)
		if !strings.HasPrefix(u, "stun:") || len(stunURLs) >= 8 {
			return
		}
		key := strings.ToLower(u)
		if _, ok := seenStun[key]; ok {
			return
		}
		seenStun[key] = struct{}{}
		stunURLs = append(stunURLs, u)
	}

	stunHost := strings.TrimSpace(cfg.StunHost)
	if stunHost == "" {
		stunHost = strings.TrimSpace(cfg.TurnHost)
	}
	if stunHost != "" {
		stunPort := cfg.StunPort
		if stunPort <= 0 {
			stunPort = cfg.TurnPort
		}
		if stunPort <= 0 {
			stunPort = 3478
		}
		appendStun("stun:" + formatHostPort(stunHost, stunPort))
	}
	extraStun := cfg.ExtraStunURLs
	if len(extraStun) == 0 {
		extraStun = DefaultExtraStunURLs
	}
	for _, u := range extraStun {
		appendStun(u)
	}
	// Keep the configured primary and the existing IPv4 order. IPv6
	// literals use the same deduplication and eight-endpoint budget.
	for _, u := range mappedIPv6 {
		appendStun(u)
	}
	if len(stunURLs) > 0 {
		servers = append(servers, IceServerEntry{URLs: stunURLs})
	}

	var legacy *LegacyTurnConfig
	turnHost := strings.TrimSpace(cfg.TurnHost)
	if turnHost != "" && cfg.TurnSecret != "" {
		// Validate host doesn't contain scheme/whitespace
		if _, _, err := net.SplitHostPort(formatHostPort(turnHost, cfg.TurnPort)); err == nil {
			u, cred, exp := CoturnCredentials(cfg.TurnSecret, userTag, ttl, now)
			expiresAt = exp
			hp := formatHostPort(turnHost, cfg.TurnPort)
			servers = append(servers, IceServerEntry{
				URLs: []string{
					"turn:" + hp + "?transport=udp",
					"turn:" + hp + "?transport=tcp",
				},
				Username:   u,
				Credential: cred,
				ExpiresAt:  exp,
			})
			port := cfg.TurnPort
			if port <= 0 {
				port = 3478
			}
			legacy = &LegacyTurnConfig{
				Host:      turnHost,
				Port:      port,
				Username:  u,
				Password:  cred,
				ExpiresAt: exp,
			}
		}
	}

	ice := &IceConfig{
		Version:   1,
		ID:        id,
		ExpiresAt: expiresAt,
		Servers:   servers,
	}
	return ice, legacy
}
