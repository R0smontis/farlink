import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/signaling_binding.dart';
import '../widgets/home_icon.dart';

/// Local preview only: pasting a link never opens it or contacts the host.
class SignalingBindingDialog extends StatefulWidget {
  const SignalingBindingDialog({super.key});

  @override
  State<SignalingBindingDialog> createState() => _SignalingBindingDialogState();
}

class _SignalingBindingDialogState extends State<SignalingBindingDialog> {
  SignalingBinding? _endpoint;
  bool _invalid = false;

  @override
  Widget build(BuildContext context) => ShadDialog(
    closeIcon: const HomeDialogClose(),
    title: const Text('绑定信令服务器'),
    description: const Text(
      '仅用于首次配置。请核对管理员提供的地址：确认后，本机会连接此信令服务器。绑定不会登录账号或信任远程设备。',
    ),
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('取消'),
      ),
      ShadButton(
        enabled: _endpoint != null,
        onPressed: _endpoint == null
            ? null
            : () => Navigator.of(context).pop(_endpoint),
        child: const Text('确认绑定'),
      ),
    ],
    child: Padding(
      padding: const EdgeInsets.symmetric(vertical: 12),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          ShadInput(
            autofocus: true,
            placeholder: const Text('粘贴 wss:// 绑定地址'),
            onChanged: (input) => setState(() {
              _endpoint = SignalingBinding.tryParse(input);
              _invalid = input.isNotEmpty && _endpoint == null;
            }),
          ),
          if (_invalid) const Text('请输入有效的 wss:// 地址，不要包含账号、查询参数或片段。'),
          if (_endpoint case final target?) ...[
            const SizedBox(height: 8),
            const Text('将绑定到：'),
            Text(target.displayUrl, textDirection: TextDirection.ltr),
          ],
        ],
      ),
    ),
  );
}
