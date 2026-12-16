package api

import (
	"errors"
	"net/http"
	"strings"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
	"github.com/R0smontis/farlink/server/internal/store"
)

type registerRequest struct {
	InviteCode string `json:"invite_code"`
	Username   string `json:"username"`
	Password   string `json:"password"`
}

type deviceBindPayload struct {
	DeviceID         string `json:"device_id"`
	PublicKey        string `json:"public_key"`
	HostName         string `json:"host_name"`
	WakeMAC          string `json:"wake_mac,omitempty"`
	QuickLaunchJSON  string `json:"quick_launch_json,omitempty"`
	Alias            string `json:"alias,omitempty"`
	Platform         string `json:"platform"`
	Timestamp        int64  `json:"timestamp"`
	Signature        string `json:"signature"`
	AutoTrustEnabled *bool  `json:"auto_trust_enabled,omitempty"`
}

type loginRequest struct {
	Username string            `json:"username"`
	Password string            `json:"password"`
	TOTPCode string            `json:"totp_code,omitempty"`
	Device   deviceBindPayload `json:"device"`
}

type refreshRequest struct {
	RefreshToken string `json:"refresh_token"`
}

type logoutRequest struct {
	UnbindDevice *bool `json:"unbind_device,omitempty"`
}

type totpCodeRequest struct {
	Code string `json:"code"`
}

func userSummary(u *store.User) map[string]any {
	return map[string]any{
		"id":           u.ID,
		"username":     u.Username,
		"is_admin":     u.IsAdmin,
		"totp_enabled": u.TOTPEnabled,
		"created_at":   u.CreatedAt,
	}
}

func (s *Server) handleRegister(w http.ResponseWriter, r *http.Request) {
	if s.cfg.RegistrationMode != "invite_or_admin_only" {
		writeError(w, http.StatusForbidden, "registration_disabled", "Registration is disabled")
		return
	}
	var req registerRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	if strings.TrimSpace(req.InviteCode) == "" {
		writeError(w, http.StatusForbidden, "invite_required", "Valid invite code is required")
		return
	}
	user, err := s.store.RegisterWithInvite(req.InviteCode, req.Username, req.Password, time.Now())
	if err != nil {
		if errors.Is(err, store.ErrConflict) {
			writeError(w, http.StatusConflict, "username_taken", "Username already exists")
			return
		}
		writeError(w, http.StatusBadRequest, "registration_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{
		"user": userSummary(user),
	})
}

func (s *Server) handleLogin(w http.ResponseWriter, r *http.Request) {
	now := time.Now()
	var req loginRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	normUser := store.NormalizeUsername(req.Username)
	limitKey := "acct|" + clientIP(r) + "|" + normUser
	if allowed, retryAfter := s.limiter.Check(limitKey, now); !allowed {
		writeJSON(w, http.StatusTooManyRequests, map[string]any{
			"error":       "rate_limited",
			"message":     "Too many login attempts",
			"retry_after": retryAfter,
		})
		return
	}

	user, err := s.store.GetUserByUsername(normUser)
	if err != nil || user.Disabled || !auth.VerifyPassword(req.Password, user.PasswordHash) {
		s.limiter.RecordFailure(limitKey, now)
		writeError(w, http.StatusUnauthorized, "invalid_credentials", "Invalid username or password")
		return
	}

	if user.TOTPEnabled {
		if strings.TrimSpace(req.TOTPCode) == "" {
			writeError(w, http.StatusUnauthorized, "totp_required", "TOTP verification code required")
			return
		}
		if !auth.VerifyTOTP(user.TOTPSecret, req.TOTPCode, now) {
			s.limiter.RecordFailure(limitKey, now)
			writeError(w, http.StatusUnauthorized, "invalid_totp", "Invalid TOTP verification code")
			return
		}
	}

	// Enforce Ed25519 device-key binding signature on every login
	devID := strings.TrimSpace(req.Device.DeviceID)
	pubKey := strings.TrimSpace(req.Device.PublicKey)
	if devID == "" || !auth.IsLowerHex(pubKey, 32) {
		writeError(w, http.StatusBadRequest, "invalid_device_binding", "Valid device_id and Ed25519 public_key are required")
		return
	}
	if !auth.VerifyAccountBind(normUser, devID, pubKey, req.Device.Timestamp, req.Device.Signature, now) {
		writeError(w, http.StatusUnauthorized, "invalid_device_signature", "Device Ed25519 binding signature verification failed")
		return
	}
	fp, err := auth.Fingerprint(pubKey)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_device_binding", "Invalid public key")
		return
	}

	s.limiter.Reset(limitKey)

	autoTrust := req.Device.AutoTrustEnabled != nil && *req.Device.AutoTrustEnabled
	change, err := s.store.UpsertAccountDevice(store.AccountDevice{
		UserID:           user.ID,
		DeviceID:         devID,
		PublicKey:        pubKey,
		Fingerprint:      fp,
		HostName:         req.Device.HostName,
		WakeMAC:          req.Device.WakeMAC,
		QuickLaunchJSON:  req.Device.QuickLaunchJSON,
		Alias:            req.Device.Alias,
		Platform:         strings.TrimSpace(req.Device.Platform),
		AutoTrustEnabled: autoTrust,
	}, now)
	if err != nil {
		if errors.Is(err, store.ErrInvalidWakeMAC) {
			writeError(w, http.StatusBadRequest, "invalid_mac", err.Error())
			return
		}
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusUnauthorized, "invalid_device_binding", "Device does not match its signaling identity")
			return
		}
		writeError(w, http.StatusInternalServerError, "bind_failed", "Failed to bind device to account")
		return
	}
	bound := change.Device
	for _, old := range change.Revoked {
		s.hub.NotifyDeviceUnbound(old, "rebound", bound.PublicKey)
	}
	bound.Online = s.hub.IsOnline(bound.DeviceID)
	s.hub.RefreshAccountBinding(bound.PublicKey)

	accessTok, refreshTok, sess, err := s.store.CreateSession(
		user.ID, bound.DeviceID, bound.PublicKey,
		s.cfg.AccessTokenTTLSec, s.cfg.RefreshTokenTTLSec, now,
	)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "session_failed", "Failed to create session")
		return
	}

	meshPeers, _ := s.store.ListTrustMeshPeers(user.ID, bound.DeviceID)
	for i := range meshPeers {
		meshPeers[i].Online = s.hub.IsOnline(meshPeers[i].DeviceID)
	}

	if change.Joined {
		s.hub.NotifyAccountEvent(user.ID, map[string]any{
			"type": "account_device_joined", "device": bound, "joined_at": now.Unix(),
		}, "", bound.PublicKey)
	} else if change.Updated {
		s.notifyDeviceUpdated(user.ID, bound)
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"user":               userSummary(user),
		"device":             bound,
		"access_token":       accessTok,
		"refresh_token":      refreshTok,
		"access_expires_at":  sess.AccessExpiresAt,
		"refresh_expires_at": sess.RefreshExpiresAt,
		"trust_mesh":         meshPeers,
	})
}

func (s *Server) handleRefresh(w http.ResponseWriter, r *http.Request) {
	var req refreshRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	accessTok, refreshTok, user, sess, err := s.store.RotateSession(
		strings.TrimSpace(req.RefreshToken),
		s.cfg.AccessTokenTTLSec, s.cfg.RefreshTokenTTLSec, time.Now(),
	)
	if err != nil {
		writeError(w, http.StatusUnauthorized, "invalid_refresh_token", "Refresh token is invalid or expired")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"user":               userSummary(user),
		"access_token":       accessTok,
		"refresh_token":      refreshTok,
		"access_expires_at":  sess.AccessExpiresAt,
		"refresh_expires_at": sess.RefreshExpiresAt,
	})
}

func (s *Server) handleLogout(w http.ResponseWriter, r *http.Request) {
	user, sess, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req logoutRequest
	_ = decodeJSON(r, &req)
	unbind := true
	if req.UnbindDevice != nil {
		unbind = *req.UnbindDevice
	}

	if unbind {
		removed, err := s.store.DeleteAccountDevice(user.ID, sess.DeviceID)
		if err != nil && !errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusInternalServerError, "logout_failed", "Failed to remove the device binding")
			return
		}
		if removed != nil {
			s.hub.NotifyDeviceUnbound(*removed, "logout", "")
		}
	} else if err := s.store.RevokeSession(sess.ID); err != nil {
		writeError(w, http.StatusInternalServerError, "logout_failed", "Failed to end the account session")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleMe(w http.ResponseWriter, r *http.Request) {
	user, sess, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	dev, _ := s.store.GetAccountDevice(user.ID, sess.DeviceID)
	if dev != nil {
		dev.Online = s.hub.IsOnline(dev.DeviceID)
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"user":   userSummary(user),
		"device": dev,
	})
}

func (s *Server) handleTOTPSetup(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	secret, err := auth.GenerateTOTPSecret()
	if err != nil {
		writeError(w, http.StatusInternalServerError, "totp_error", "Failed to generate TOTP secret")
		return
	}
	if err := s.store.SetUserTOTPSecret(user.ID, secret, false, time.Now()); err != nil {
		writeError(w, http.StatusInternalServerError, "totp_error", "Failed to save TOTP secret")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"secret": secret,
		"uri":    auth.TOTPURI(s.cfg.TOTPIssuer, user.Username, secret),
	})
}

func (s *Server) handleTOTPConfirm(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req totpCodeRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	if user.TOTPSecret == "" || !auth.VerifyTOTP(user.TOTPSecret, req.Code, time.Now()) {
		writeError(w, http.StatusBadRequest, "invalid_totp", "Invalid TOTP verification code")
		return
	}
	if err := s.store.SetUserTOTPSecret(user.ID, user.TOTPSecret, true, time.Now()); err != nil {
		writeError(w, http.StatusInternalServerError, "totp_error", "Failed to enable TOTP")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"totp_enabled": true})
}

func (s *Server) handleTOTPDisable(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req totpCodeRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	if user.TOTPEnabled && !auth.VerifyTOTP(user.TOTPSecret, req.Code, time.Now()) {
		writeError(w, http.StatusBadRequest, "invalid_totp", "Invalid TOTP verification code")
		return
	}
	if err := s.store.SetUserTOTPSecret(user.ID, "", false, time.Now()); err != nil {
		writeError(w, http.StatusInternalServerError, "totp_error", "Failed to disable TOTP")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"totp_enabled": false})
}
