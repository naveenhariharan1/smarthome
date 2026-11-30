"""Generate official Flutter platform scaffolding, preserve custom files, add permissions."""
import pathlib, shutil, subprocess, tempfile, xml.etree.ElementTree as ET, plistlib, argparse
parser=argparse.ArgumentParser()
parser.add_argument("--android-only",action="store_true")
args=parser.parse_args()
root=pathlib.Path(__file__).resolve().parent
if not shutil.which('flutter'):raise SystemExit('Install Flutter stable (3.32+), then run this script again.')
with tempfile.TemporaryDirectory() as tmp:
    out=pathlib.Path(tmp)/'smarthome'
    subprocess.run(['flutter','create','--no-pub','--platforms='+('android' if args.android_only else 'android,ios'),'--org','com.example','--project-name','smarthome',str(out)],check=True)
    for name in (('android',) if args.android_only else ('android','ios')):
        if not (root/name).exists():shutil.copytree(out/name,root/name)
    for name in ('.metadata','analysis_options.yaml'):
        if not (root/name).exists():shutil.copy2(out/name,root/name)
ns='http://schemas.android.com/apk/res/android';ET.register_namespace('android',ns)
p=root/'android/app/src/main/AndroidManifest.xml';tree=ET.parse(p);m=tree.getroot();existing={e.get('{'+ns+'}name') for e in m.findall('uses-permission')}
for perm,extra in [('INTERNET',{}),('BLUETOOTH',{'maxSdkVersion':'30'}),('BLUETOOTH_ADMIN',{'maxSdkVersion':'30'}),('ACCESS_FINE_LOCATION',{'maxSdkVersion':'30'}),('BLUETOOTH_SCAN',{'usesPermissionFlags':'neverForLocation'}),('BLUETOOTH_CONNECT',{}),('RECORD_AUDIO',{})]:
    name='android.permission.'+perm
    if name not in existing:ET.SubElement(m,'uses-permission',{'{'+ns+'}name':name,**{'{'+ns+'}'+k:v for k,v in extra.items()}})
app=m.find('application');app.set('{'+ns+'}label','SmartHome');app.set('{'+ns+'}usesCleartextTraffic','false');app.set('{'+ns+'}allowBackup','false');tree.write(p,encoding='utf-8',xml_declaration=True)
# record 6 requires Android minSdk 23 and iOS 12; choose Android 23 / iOS 13.
for p in (root/'android/app/build.gradle.kts',root/'android/app/build.gradle'):
    if p.exists():
        s=p.read_text().replace('minSdk = flutter.minSdkVersion','minSdk = 23').replace('minSdkVersion flutter.minSdkVersion','minSdkVersion 23');p.write_text(s)
if not args.android_only:
    p=root/'ios/Runner/Info.plist';d=plistlib.loads(p.read_bytes());d.update(CFBundleDisplayName='SmartHome',NSBluetoothAlwaysUsageDescription='Connect to the SmartHome hub for Wi-Fi setup.',NSBluetoothPeripheralUsageDescription='Connect to the SmartHome hub.',NSMicrophoneUsageDescription='Record your spoken smart home commands.',NSLocalNetworkUsageDescription='Connect directly to your home server on Wi-Fi.');p.write_bytes(plistlib.dumps(d))
    p=root/'ios/Podfile'
    if p.exists():
        s=p.read_text().replace("# platform :ios, '12.0'","platform :ios, '13.0'").replace("# platform :ios, '13.0'","platform :ios, '13.0'");p.write_text(s)
    # Secure storage requires Keychain entitlements on iOS; add on both debug/release.
    for name in ('DebugProfile','Release'):
        p=root/f'ios/Runner/{name}.entitlements';d=plistlib.loads(p.read_bytes()) if p.exists() else {};d['keychain-access-groups']=['$(AppIdentifierPrefix)$(PRODUCT_BUNDLE_IDENTIFIER)'];p.write_bytes(plistlib.dumps(d))
    p=root/'ios/Runner.xcodeproj/project.pbxproj';s=p.read_text();import re
    # Only Runner app configurations have this exact bundle ID, not RunnerTests.
    s=re.sub(r'(PRODUCT_BUNDLE_IDENTIFIER = com\.example\.smarthome;)',r'CODE_SIGN_ENTITLEMENTS = Runner/DebugProfile.entitlements;\n\t\t\t\t\1',s) if 'CODE_SIGN_ENTITLEMENTS = Runner/' not in s else s;p.write_text(s)
from install_brand import install_android, install_ios
install_android()
if not args.android_only: install_ios()
subprocess.run(['flutter','pub','get'],cwd=root,check=True)
print('Scaffolds generated. Run flutter analyze, flutter test, flutter run on real hardware.')
