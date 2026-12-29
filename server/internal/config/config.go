package config

import (
	"encoding/json"
	"fmt"
	"os"
	"time"
)

const ServerVersion = "farlink-server-1.0.0"

// Config controls the lightweight Farlink signaling & account server.
type Config struct {
	ListenAddr     string `json:"listen_addr"`
	TLSCertFile    string `json:"tls_cert_file"`
	TLSKeyFile     string `json:"tls_key_file"`
	AllowInsecure  bool   `json:"allow_insecure"` // Only for local testing behind TLS-terminating proxy
	DBPath         string `json:"db_path"`
	PublicBaseURL  string `json:"public_base_url"`

	// STUN / Coturn ephemeral credential settings
	StunHost          string   `json:"stun_host"`
	StunPort          int      `json:"stun_port"`
	ExtraStunURLs     []string `json:"extra_stun_urls,omitempty"`
	IPv6StunURLs      []string `json:"ipv6_stun_urls,omitempty"`
	TurnHost          string   `json:"turn_host"`
	TurnPort          int      `json:"turn_port"`
	TurnSecret        string   `json:"turn_secret"`
	TurnCredentialTTL int      `json:"turn_credential_ttl_seconds"` // default 3600

	// Auth / Security policy
	RegistrationMode      string `json:"registration_mode"` // "invite_or_admin_only" (default)
	AccessTokenTTLSec     int    `json:"access_token_ttl_seconds"`
	RefreshTokenTTLSec    int    `json:"refresh_token_ttl_seconds"`
	ReconnectTokenTTLSec  int    `json:"reconnect_token_ttl_seconds"`
	HeartbeatTimeoutSec   int    `json:"heartbeat_timeout_seconds"`
	AuthMaxFailures       int    `json:"auth_max_failures"`
	AuthWindowSec         int    `json:"auth_window_seconds"`
	AuthBlockSec          int    `json:"auth_block_seconds"`
	TOTPIssuer            string `json:"totp_issuer"`
}

func Default() Config {
	return Config{
		ListenAddr:           ":9099",
		DBPath:               "farlink-server.db",
		StunPort:             3478,
		TurnPort:             3478,
		TurnCredentialTTL:    3600,
		RegistrationMode:     "invite_or_admin_only",
		AccessTokenTTLSec:    3600,
		RefreshTokenTTLSec:   30 * 24 * 3600,
		ReconnectTokenTTLSec: 7 * 24 * 3600,
		HeartbeatTimeoutSec:  18,
		AuthMaxFailures:      8,
		AuthWindowSec:        60,
		AuthBlockSec:         30,
		TOTPIssuer:           "Farlink",
	}
}

func LoadFile(path string) (Config, error) {
	cfg := Default()
	data, err := os.ReadFile(path)
	if err != nil {
		return cfg, fmt.Errorf("read config %s: %w", path, err)
	}
	if err := json.Unmarshal(data, &cfg); err != nil {
		return cfg, fmt.Errorf("parse config %s: %w", path, err)
	}
	cfg.ApplyDefaults()
	return cfg, nil
}

func (c *Config) ApplyDefaults() {
	def := Default()
	if c.ListenAddr == "" {
		c.ListenAddr = def.ListenAddr
	}
	if c.DBPath == "" {
		c.DBPath = def.DBPath
	}
	if c.StunPort <= 0 {
		c.StunPort = def.StunPort
	}
	if c.TurnPort <= 0 {
		c.TurnPort = def.TurnPort
	}
	if c.TurnCredentialTTL <= 0 {
		c.TurnCredentialTTL = def.TurnCredentialTTL
	}
	if c.RegistrationMode == "" {
		c.RegistrationMode = def.RegistrationMode
	}
	if c.AccessTokenTTLSec <= 0 {
		c.AccessTokenTTLSec = def.AccessTokenTTLSec
	}
	if c.RefreshTokenTTLSec <= 0 {
		c.RefreshTokenTTLSec = def.RefreshTokenTTLSec
	}
	if c.ReconnectTokenTTLSec <= 0 {
		c.ReconnectTokenTTLSec = def.ReconnectTokenTTLSec
	}
	if c.HeartbeatTimeoutSec <= 0 {
		c.HeartbeatTimeoutSec = def.HeartbeatTimeoutSec
	}
	if c.AuthMaxFailures <= 0 {
		c.AuthMaxFailures = def.AuthMaxFailures
	}
	if c.AuthWindowSec <= 0 {
		c.AuthWindowSec = def.AuthWindowSec
	}
	if c.AuthBlockSec <= 0 {
		c.AuthBlockSec = def.AuthBlockSec
	}
	if c.TOTPIssuer == "" {
		c.TOTPIssuer = def.TOTPIssuer
	}
}

func (c Config) HeartbeatTimeout() time.Duration {
	return time.Duration(c.HeartbeatTimeoutSec) * time.Second
}
