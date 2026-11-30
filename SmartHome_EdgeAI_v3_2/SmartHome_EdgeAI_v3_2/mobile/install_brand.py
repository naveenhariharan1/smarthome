"""Install bundled launcher assets into Flutter-generated platform directories.

No Pillow, network access or platform-specific icon generator required.
Run after bootstrap creates the Android/iOS directories.
"""
from pathlib import Path
import json
import shutil
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent
ASSETS = ROOT / 'brand_resources'


def copy(src: str, destination: Path) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(ASSETS / src, destination)


def install_android() -> None:
    res = ROOT / 'android/app/src/main/res'
    if not res.is_dir():
        raise RuntimeError('Generate Android scaffolding first')
    for density, legacy, adaptive in [('mdpi', 48, 108), ('hdpi', 72, 162),
                                      ('xhdpi', 96, 216), ('xxhdpi', 144, 324),
                                      ('xxxhdpi', 192, 432)]:
        copy(f'icon-{legacy}.png', res / f'mipmap-{density}/ic_launcher.png')
        copy(f'foreground-{adaptive}.png', res / f'drawable-{density}/smarthome_foreground.png')
    adaptive = res / 'mipmap-anydpi-v26/ic_launcher.xml'
    adaptive.parent.mkdir(parents=True, exist_ok=True)
    adaptive.write_text('''<?xml version="1.0" encoding="utf-8"?>
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background android:drawable="@color/smarthome_launch_background" />
    <foreground android:drawable="@drawable/smarthome_foreground" />
    <monochrome android:drawable="@drawable/smarthome_foreground" />
</adaptive-icon>
''')
    (res / 'values').mkdir(exist_ok=True)
    (res / 'values/smarthome_brand.xml').write_text('''<resources>
    <color name="smarthome_launch_background">#0D121A</color>
</resources>
''')
    for directory in ('drawable', 'drawable-v21'):
        p = res / directory / 'launch_background.xml'
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text('''<?xml version="1.0" encoding="utf-8"?>
<layer-list xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:drawable="@color/smarthome_launch_background" />
</layer-list>
''')
    # On Android 12+, the OS supplies the first, mandatory splash. Match colors.
    for base, versioned in [('values', 'values-v31'), ('values-night', 'values-night-v31')]:
        source = res / base / 'styles.xml'
        if not source.exists():
            source = res / 'values/styles.xml'
        tree = ET.parse(source)
        launch = tree.getroot().find("style[@name='LaunchTheme']")
        if launch is None:
            raise RuntimeError(f'LaunchTheme missing from {source}')
        for name, value in [('android:windowSplashScreenBackground', '@color/smarthome_launch_background'),
                            ('android:windowSplashScreenAnimatedIcon', '@mipmap/ic_launcher')]:
            node = launch.find(f"item[@name='{name}']")
            if node is None:
                node = ET.SubElement(launch, 'item', {'name': name})
            node.text = value
        target = res / versioned / 'styles.xml'
        target.parent.mkdir(parents=True, exist_ok=True)
        tree.write(target, encoding='utf-8', xml_declaration=True)


def install_ios() -> None:
    runner = ROOT / 'ios/Runner'
    iconset = runner / 'Assets.xcassets/AppIcon.appiconset'
    # Support both legacy multi-resolution and universal Xcode icon slots.
    manifest = iconset / 'Contents.json'
    contents = json.loads(manifest.read_text())
    for i, slot in enumerate(contents['images']):
        if not slot.get('size'):
            continue
        points = float(slot['size'].split('x')[0])
        scale = float(slot.get('scale', '1x').rstrip('x'))
        size = round(points * scale)
        filename = slot.get('filename') or f'SmartHome-{size}-{i}.png'
        copy(f'icon-{size}.png', iconset / filename)
        slot['filename'] = filename
    manifest.write_text(json.dumps(contents, indent=2) + '\n')
    launchset = runner / 'Assets.xcassets/LaunchImage.imageset'
    if launchset.is_dir():
        manifest = launchset / 'Contents.json'
        contents = json.loads(manifest.read_text())
        for slot in contents['images']:
            scale = slot.get('scale', '1x')
            name = slot.get('filename') or f'LaunchImage-{scale}.png'
            copy(f'launch-{scale}.png', launchset / name)
            slot['filename'] = name
        manifest.write_text(json.dumps(contents, indent=2) + '\n')
    storyboard = runner / 'Base.lproj/LaunchScreen.storyboard'
    tree = ET.parse(storyboard)
    for color in tree.getroot().iter('color'):
        if color.get('key') == 'backgroundColor':
            color.attrib.clear()
            color.attrib.update(key='backgroundColor', red='0.05098', green='0.07059',
                                blue='0.10196', alpha='1', colorSpace='custom', customColorSpace='sRGB')
    for img in tree.getroot().iter('image'):
        if img.get('name') == 'LaunchImage':
            img.set('width', '128')
            img.set('height', '128')
    tree.write(storyboard, encoding='utf-8', xml_declaration=True)


if __name__ == '__main__':
    install_android()
    install_ios()
    print('SmartHome launcher icons and native launch backgrounds installed.')
