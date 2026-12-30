import 'dart:async';
import 'dart:typed_data';
import 'dart:ui' as ui;

import 'package:cupertino_ui/cupertino_ui.dart';
import 'package:flutter/rendering.dart';

import '../../core/native_bridge.dart';

/// A single in-memory image, detached from the decoder and Flutter image cache.
/// Never persist it or let a late capture paint into a replacement session.
Future<ui.Image?> freezeSessionFrame({
  required String remoteId,
  required int? textureId,
  Future<Uint8List?>? mobileFrame,
}) async {
  try {
    final Uint8List? bytes;
    if (mobileFrame != null) {
      bytes = await mobileFrame;
    } else {
      if (textureId == null) return null;
      final picture = await FarlinkNativeBridge.captureSessionFrame(
        remoteId,
        textureId,
        1920,
        1920,
      );
      bytes = picture?.bytes;
    }
    if (bytes == null) return null;
    final codec = await ui.instantiateImageCodec(bytes);
    try {
      return (await codec.getNextFrame()).image;
    } finally {
      codec.dispose();
    }
  } catch (_) {
    return null;
  }
}

Future<ui.Image?> freezeFlutterViewport(GlobalKey viewport) async {
  try {
    final boundary = viewport.currentContext?.findRenderObject();
    if (boundary is RenderRepaintBoundary &&
        boundary.attached &&
        boundary.hasSize &&
        !boundary.size.isEmpty) {
      return await boundary.toImage(
        pixelRatio: (1920 / boundary.size.longestSide).clamp(0.1, 1.0),
      );
    }
  } catch (_) {
    // The platform can already have retired the texture after a fast exit.
  }
  return null;
}

class HostUpdateScreen extends StatefulWidget {
  const HostUpdateScreen({
    super.key,
    required this.image,
    required this.reconnecting,
    required this.autoReconnect,
    required this.onDisconnect,
    required this.deviceName,
    this.texture,
    this.aspectRatio = 16 / 9,
  });

  final Future<ui.Image?> image;
  final bool reconnecting;
  final bool autoReconnect;
  final VoidCallback onDisconnect;
  final String deviceName;
  final int? texture;
  final double aspectRatio;

  @override
  State<HostUpdateScreen> createState() => _HostUpdateScreenState();
}

class _HostUpdateScreenState extends State<HostUpdateScreen> {
  ui.Image? _still;

  @override
  void initState() {
    super.initState();
    unawaited(
      widget.image.then((image) {
        if (!mounted) {
          image?.dispose();
        } else if (image != null) {
          setState(() => _still = image);
        }
      }),
    );
  }

  @override
  void dispose() {
    _still?.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return PopScope(
      canPop: false,
      onPopInvokedWithResult: (popped, _) {
        if (!popped) widget.onDisconnect();
      },
      child: ColoredBox(
        color: const Color(0xff111217),
        child: Stack(
          fit: StackFit.expand,
          children: [
            if (_still != null)
              RawImage(image: _still, fit: BoxFit.contain)
            else if (widget.texture != null)
              Center(
                child: AspectRatio(
                  aspectRatio: widget.aspectRatio,
                  child: Texture(textureId: widget.texture!, freeze: true),
                ),
              ),
            const ColoredBox(color: Color(0x48000000)),
            SafeArea(
              child: Center(
                child: SingleChildScrollView(
                  child: Container(
                    constraints: const BoxConstraints(maxWidth: 292),
                    margin: const EdgeInsets.all(16),
                    padding: const EdgeInsets.fromLTRB(28, 24, 28, 12),
                    decoration: BoxDecoration(
                      color: const Color(0xe62a2b31),
                      borderRadius: BorderRadius.circular(18),
                      border: Border.all(color: const Color(0x24ffffff)),
                      boxShadow: const [
                        BoxShadow(
                          color: Color(0x42000000),
                          blurRadius: 26,
                          offset: Offset(0, 10),
                        ),
                      ],
                    ),
                    child: DefaultTextStyle(
                      style: const TextStyle(
                        color: Color(0xffffffff),
                        fontSize: 14,
                      ),
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          const CupertinoActivityIndicator(
                            radius: 12,
                            color: Color(0xffffffff),
                          ),
                          const SizedBox(height: 14),
                          Semantics(
                            liveRegion: true,
                            child: Text(
                              widget.reconnecting ? '正在重新连接' : '对端更新中',
                              style: const TextStyle(
                                fontSize: 17,
                                fontWeight: FontWeight.w600,
                              ),
                            ),
                          ),
                          const SizedBox(height: 8),
                          Text(
                            widget.deviceName,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: const TextStyle(color: Color(0xccffffff)),
                          ),
                          const SizedBox(height: 3),
                          Text(
                            !widget.autoReconnect
                                ? '更新后请在此窗口重新验证'
                                : widget.reconnecting
                                ? '正在恢复远控画面'
                                : '更新完成后将在此窗口自动重连',
                            textAlign: TextAlign.center,
                            style: const TextStyle(
                              color: Color(0xccffffff),
                              fontSize: 13,
                            ),
                          ),
                          CupertinoButton(
                            onPressed: widget.onDisconnect,
                            child: const Text(
                              '断开连接',
                              style: TextStyle(
                                fontSize: 14,
                                color: Color(0xff8bbdff),
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}
