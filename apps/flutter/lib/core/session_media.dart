class SessionMediaState {
  const SessionMediaState({
    this.binding,
    this.trueColorRequested = false,
    this.chroma = 'unknown',
    this.decodedBits = 0,
    this.texture = 'unknown',
    this.hdrInput = false,
    this.hdrRequested = false,
    this.hdrActive = false,
    this.hdrUnavailable,
    this.trueColorUnavailable,
    this.colorSwitchUnavailable,
    this.trueColorResult,
    this.turnTransport,
    this.turnState,
    this.turnError,
    this.turnUnavailable,
    this.turnTransports = 0,
    this.audioDataEncrypted,
    this.gamepad,
    this.virtualMicrophone = false,
    this.microphonePending = false,
    this.microphoneActive = false,
    this.microphoneUnavailable,
    this.microphoneError,
  });

  factory SessionMediaState.fromCore(Object? value) {
    if (value is! Map<String, dynamic>) return const SessionMediaState();
    String? text(String key) => switch (value[key]) {
      final String s when s.isNotEmpty => s,
      _ => null,
    };
    return SessionMediaState(
      binding: value['binding'] is int ? value['binding'] as int : null,
      trueColorRequested: value['true_color_requested'] == true,
      chroma: text('chroma') ?? 'unknown',
      decodedBits: (value['decoded_bits'] as num?)?.toInt() ?? 0,
      texture: text('texture') ?? 'unknown',
      hdrInput: value['hdr_input'] == true,
      hdrRequested: value['hdr_requested'] == true,
      hdrActive: value['hdr_active'] == true,
      hdrUnavailable: text('hdr_unavailable'),
      trueColorUnavailable: text('true_color_unavailable'),
      colorSwitchUnavailable: text('color_switch_unavailable'),
      trueColorResult: text('true_color_result'),
      turnTransport: text('turn_transport'),
      turnState: text('turn_state'),
      turnError: text('turn_error'),
      turnUnavailable: text('turn_unavailable'),
      turnTransports: value['turn_transports'] as int? ?? 0,
      audioDataEncrypted: value['audio_data_encrypted'] as bool?,
      gamepad: text('gamepad'),
      virtualMicrophone: value['virtual_microphone'] == true,
      microphonePending: value['microphone_pending'] == true,
      microphoneActive: value['microphone_active'] == true,
      microphoneUnavailable: text('microphone_unavailable'),
      microphoneError: text('microphone_error'),
    );
  }

  final int? binding;
  final bool trueColorRequested;
  final String chroma;
  final int decodedBits;
  final String texture;
  final bool hdrInput;
  final bool hdrRequested;
  final bool hdrActive;
  final String? hdrUnavailable;
  final String? trueColorUnavailable;
  final String? colorSwitchUnavailable;
  final String? trueColorResult;
  final String? turnTransport;
  final String? turnState;
  final String? turnError;
  final String? turnUnavailable;
  final int turnTransports;
  final bool? audioDataEncrypted;
  final String? gamepad;
  final bool virtualMicrophone;
  final bool microphonePending;
  final bool microphoneActive;
  final String? microphoneUnavailable;
  final String? microphoneError;

  SessionMediaState copyWith({
    String? chroma,
    int? decodedBits,
    String? texture,
    bool? hdrInput,
    bool? hdrRequested,
    bool? hdrActive,
    String? hdrUnavailable,
    bool? audioDataEncrypted,
  }) => SessionMediaState(
    binding: binding,
    trueColorRequested: trueColorRequested,
    chroma: chroma ?? this.chroma,
    decodedBits: decodedBits ?? this.decodedBits,
    texture: texture ?? this.texture,
    hdrInput: hdrInput ?? this.hdrInput,
    hdrRequested: hdrRequested ?? this.hdrRequested,
    hdrActive: hdrActive ?? this.hdrActive,
    hdrUnavailable: hdrUnavailable ?? this.hdrUnavailable,
    trueColorUnavailable: trueColorUnavailable,
    colorSwitchUnavailable: colorSwitchUnavailable,
    trueColorResult: trueColorResult,
    turnTransport: turnTransport,
    turnState: turnState,
    turnError: turnError,
    turnUnavailable: turnUnavailable,
    turnTransports: turnTransports,
    audioDataEncrypted: audioDataEncrypted ?? this.audioDataEncrypted,
    gamepad: gamepad,
    virtualMicrophone: virtualMicrophone,
    microphonePending: microphonePending,
    microphoneActive: microphoneActive,
    microphoneUnavailable: microphoneUnavailable,
    microphoneError: microphoneError,
  );

  bool get hasControls => binding != null;
  // The checkmark follows decoded frames. Keep the negotiation preference
  // separate so a peer falling back to 4:2:0 can still be pinned to it.
  bool get canSelectTrueColor =>
      hasControls && colorSwitchUnavailable == null && trueColorUnavailable == null &&
      (!trueColorRequested || trueColorResult == 'host_sent_420');
  bool get canSelectStandardColor =>
      hasControls && colorSwitchUnavailable == null && trueColorRequested;

  String? get trueColorDetail {
    final block = colorSwitchUnavailable ?? trueColorUnavailable;
    if (block != null) return sessionMediaReason(block);
    if (trueColorResult == 'host_sent_420') return '已回落到 4:2:0，点击重新协商真彩。';
    if (trueColorResult != null) return sessionMediaReason(trueColorResult);
    if (!trueColorRequested) return '切换后将在当前窗口重新连接。';
    return chroma == '444' ? null : '已请求真彩，等待画面确认。';
  }

  String? get standardColorDetail {
    if (!canSelectStandardColor) return null;
    if (hdrRequested) return '切换将关闭 HDR 并重新连接。';
    return chroma == '420' ? '固定使用 4:2:0 并重新连接。' : '切换后将在当前窗口重新连接。';
  }

  bool get microphoneRequested => microphoneActive || microphonePending;
  bool get canToggleMicrophone => hasControls &&
      (microphoneRequested || microphoneUnavailable == null);

  String? get microphoneDetail {
    if (microphoneActive && virtualMicrophone) return '正在传送，请在被控端应用中将麦克风设为 CABLE Output。';
    if (microphoneActive) return '正在向被控端传送麦克风声音';
    if (microphonePending) return '等待被控端确认收到声音';
    final reason = microphoneUnavailable ?? microphoneError;
    if (reason != null) return sessionMediaReason(reason);
    if (virtualMicrophone && hasControls) return '开启后，请在被控端应用中选择 CABLE Output。';
    return hasControls ? null : sessionMediaReason('unsupported');
  }

  String get videoFormatLabel {
    if (hdrInput && !hdrActive) return '收到 HDR，未启用 HDR 输出';
    final format = switch (chroma) {
      '444' => hdrActive ? 'HDR 4:4:4' : '真彩 4:4:4',
      '420' => hdrActive ? 'HDR 4:2:0' : '常规色彩 4:2:0',
      _ => hdrActive ? 'HDR' : '未确认',
    };
    if (decodedBits <= 0) return format;
    final output = switch (texture) {
      'hdr10' => 'HDR 10 位',
      'bgra8' => 'BGRA 8 位',
      'dxgi_bgra8' => 'BGRA 8 位 · DXGI',
      'rgba8' => 'RGBA 8 位',
      'cv_nv12' || 'nv12' => 'NV12 8 位',
      _ => null,
    };
    return '$format · 解码 $decodedBits 位${output == null ? '' : ' · $output'}';
  }

  String? get turnDetail {
    if (turnError case final reason?) return sessionMediaReason(reason);
    final transport = switch (turnTransport) {
      'udp' => 'UDP',
      'tcp' => 'TCP',
      _ => '未知传输',
    };
    return switch (turnState) {
      'connecting' => '正在建立 TURN/$transport',
      'relay' => '本次已通过 TURN/$transport 中转',
      'restoring' => '正在恢复默认连接方式',
      _ => null,
    };
  }
}

String sessionRouteLabel({
  required String traversal,
  required bool lan,
  required bool? encrypted,
}) => switch (traversal) {
  'relay' => encrypted == true ? '安全中转连接' : '中转连接',
  'lan' => '局域网直连',
  'direct' => lan ? '局域网直连' : 'P2P 打洞',
  _ => '未知',
};

String sessionMediaReason(Object? reason) => switch (reason) {
  'unsupported' => '当前核心未报告此功能。',
  'session_replaced' => '会话已更换，请在当前会话内重试。',
  'session_not_connected' => '等待会话连接。',
  'session_not_allowed' || 'microphone_not_allowed' => '当前会话未获交互控制权限。',
  'encryption_required' => '需要已确认加密的会话。',
  'assistance_disabled' => '请先开启本机的远程协助。',
  'host_voice_service' => '无人值守服务不接收麦克风，请在 Windows 登录后使用交互客户端。',
  'host_virtual_microphone_missing' => '请在被控端安装 VB-CABLE，确认 CABLE Input 和 CABLE Output 均已启用，再重新连接。',
  'host_playback_unavailable' => '被控端不支持接收远端麦克风。',
  'host_microphone_disabled' => '被控端暂未允许麦克风转发，请检查其版本和远程协助权限。',
  'host_cable_input_silent' => '被控端的 CABLE Input 已静音或音量为零。请在 Windows 声音设置的「输出」中恢复音量，再开启麦克风。',
  'host_cable_output_silent' => '被控端的 CABLE Output 已静音或音量为零。请在 Windows 声音设置的「输入」中恢复音量，再开启麦克风。',
  'host_cable_app_silent' => '被控端的 Farlink 已静音或音量为零。请在 Windows 音量合成器中恢复 Farlink 的音量，再开启麦克风。',
  'host_no_speaker' => '被控端没有可用的音频输出。',
  'host_microphone_busy' => '被控端正在处理另一个麦克风会话。',
  'host_microphone_stopped' => '被控端已停止播放麦克风声音。',
  'host_microphone_no_reply' => '被控端没有确认音频输出。',
  'microphone_foreground_required' => '请在前台远控窗口中开启麦克风。',
  'microphone_foreground_unavailable' => '当前客户端没有前台麦克风采集路径。',
  'microphone_permission' => '请在系统设置中允许 FarLink 使用麦克风。',
  'microphone_in_use' => '已有麦克风会话在使用本机音频。',
  'microphone_audio_unavailable' => '本机音频驱动不可用。',
  'no_microphone' => '本机没有检测到麦克风。',
  'microphone_open_failed' => '无法打开本机麦克风，请检查设备及系统权限。',
  'microphone_no_audio' => '被控端未确认收到麦克风声音，采集已停止。',
  'microphone_send_failed' => '麦克风声音发送失败，采集已停止。',
  'send_failed' => '会话未能发送媒体控制请求。',
  'hdr_output_unavailable' => '主控显示器未启用 HDR 或渲染器不支持 HDR，已恢复 SDR。',
  'hdr_host_unavailable' => '被控端不支持 HDR 传输，请更新 Windows 或 macOS 被控端。',
  'hdr_source_unavailable' => '未采集到 HDR，请检查 Windows HDR 屏幕或 Apple 芯片 Mac 的 macOS 15 及以上屏幕采集。',
  'hdr_requires_444' => '未协商到 HEVC 4:4:4，无法启用 HDR。',
  'hdr_requires_main10' => '未协商到 HEVC Main10，请检查被控端编码设置。',
  'hdr_decoder_unavailable' => '本机没有支持 HEVC Main10 的硬件解码器。',
  'hdr_stream_unavailable' => '未收到 10 位 PQ 视频，已恢复 SDR。请检查编码能力及其他观看连接。',
  'local_true_color_unavailable' => '控制端没有可用的 HEVC 4:4:4 解码和显示路径。',
  'host_true_color_unavailable' => '被控端尚未启用可用的 HEVC 4:4:4 编码。',
  'host_true_color_codec' => '被控端当前编码器不支持 HEVC 4:4:4。',
  'host_true_color_encoder' => '本机没有可用的 HEVC 4:4:4 编码器。',
  'host_sent_420' => '已请求 4:4:4，实际收到的是 4:2:0。',
  'active_session' => '请先结束本机的远控会话。',
  'signaling_unavailable' => '信令服务器未连接，无法重新协商。',
  'authentication_throttled' => '认证暂时受限，请稍后重试。',
  'credentials_required' => '请使用连接密码重新建立会话。',
  'relay_requires_device_id' => '局域网直连不支持 TURN，请使用设备码连接。',
  'relay_already_requested' => '本次连接已指定 TURN 中转。',
  'turn_not_configured' => '信令服务器没有为此连接提供 TURN 地址。',
  'turn_transport_unavailable' => '信令服务器未提供所选的 TURN 传输方式。',
  'relay_not_requested' => '本次连接采用默认路由。',
  'turn_connection_failed' => '无法建立所选 TURN 中转，请检查服务器配置。',
  'secure_relay_not_negotiated' => '未协商出加密的 TURN 路由。',
  'lan_unavailable' => '局域网连接暂不可用。',
  'lan_certificate_unavailable' => '无法校验局域网主机证书。',
  'lan_reconnect_failed' => '无法重新建立局域网会话。',
  'ip_family_mismatch' => '直连地址与所选 IP 版本不符，请使用对应版本的地址或先切换至自动连接。',
  _ => '无法应用媒体设置。',
};

String sessionEncryptionLabel(bool? video, bool? audioData) => switch ((video, audioData)) {
  (true, false) => '仅视频加密',
  (true, true) => '已加密',
  (true, null) => '视频已加密',
  (false, _) => '未加密',
  _ => '未知',
};
