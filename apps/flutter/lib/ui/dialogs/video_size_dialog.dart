import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/route_preferences.dart';
import '../widgets/home_dialog.dart';

Future<VideoSize?> chooseVideoSize(BuildContext context, VideoSize initial) =>
    showHomeDialog<VideoSize>(
      context: context,
      builder: (_) => _VideoSizeDialog(initial),
    );

class _VideoSizeDialog extends StatefulWidget {
  const _VideoSizeDialog(this.initial);

  final VideoSize initial;

  @override
  State<_VideoSizeDialog> createState() => _VideoSizeDialogState();
}

class _VideoSizeDialogState extends State<_VideoSizeDialog> {
  late final width = TextEditingController(text: label(widget.initial.$1));
  late final height = TextEditingController(text: label(widget.initial.$2));

  String label(int value) => value == 0 ? '' : value.toString();

  VideoSize get size =>
      (int.tryParse(width.text) ?? 0, int.tryParse(height.text) ?? 0);

  bool get valid => size != nativeVideoSize && validVideoSize(size);

  @override
  void dispose() {
    width.dispose();
    height.dispose();
    super.dispose();
  }

  Widget field(String name, TextEditingController controller) => Expanded(
    child: ShadInput(
      key: ValueKey('size-$name'),
      controller: controller,
      placeholder: Text(name),
      keyboardType: TextInputType.number,
      inputFormatters: [
        FilteringTextInputFormatter.digitsOnly,
        LengthLimitingTextInputFormatter(5),
      ],
      onChanged: (_) => setState(() {}),
    ),
  );

  @override
  Widget build(BuildContext context) => ShadDialog(
    title: const Text('自定义分辨率'),
    description: const Text('按屏幕比例缩放，不会更改对端显示器分辨率。'),
    scrollable: true,
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('取消'),
      ),
      ShadButton(
        onPressed: valid ? () => Navigator.of(context).pop(size) : null,
        child: const Text('确定'),
      ),
    ],
    child: SizedBox(
      width: 328,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              field('宽', width),
              const Padding(
                padding: EdgeInsets.symmetric(horizontal: 10),
                child: Text('×'),
              ),
              field('高', height),
            ],
          ),
          const SizedBox(height: 8),
          const Text(
            '宽、高请输入 2–16384 之间的偶数，单位为像素。',
            style: TextStyle(fontSize: 12),
          ),
        ],
      ),
    ),
  );
}
