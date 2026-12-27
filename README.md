<div align="center">

<img src="assets/veyra-app-icon.png" alt="Veyra 아이콘" width="128">

# Veyra 동영상 플레이어

**로컬·네트워크 동영상을 위한 Windows용 GPU 화질 향상 플레이어**

[내려받기 (v2.2.6-video)](https://github.com/eureak2023/Veyra-NRVideo/releases/tag/v2.2.6-video) · [원본 프로젝트](https://github.com/Likely7/Veyra-NRVideo) · [원본 README](README_UPSTREAM.md)

</div>

---

## 소개

이 저장소는 [Likely7/Veyra-NRVideo](https://github.com/Likely7/Veyra-NRVideo)의 포크입니다. 원본 Veyra는 동영상, 캡처 카드, PS5·Xbox·PC 게임 스트리밍을 하나의 실시간 GPU 화질 향상 파이프라인으로 처리하는 프로그램입니다. 이 포크는 그중 **동영상 재생**에 집중해서 다듬은 버전입니다.

- 앱이 항상 간편 재생 화면으로 시작합니다. 빈 화면을 클릭하면 파일, URL, 재생목록을 열 수 있습니다.
- PS5·Xbox·PC 스트리밍, 화면 캡처, 캡처 카드, 게임 자막(GameSub) 메뉴는 숨겼습니다. 코드는 그대로 두었습니다.
- 원본의 화질 향상 엔진(노이즈 제거, 초해상도, HDR, 프레임 생성)은 그대로 사용합니다.

현재 버전은 원본 2.2.6을 바탕으로 합니다.

## 내려받기와 설치

1. [Releases](https://github.com/eureak2023/Veyra-NRVideo/releases)에서 `Veyra-2.2.6-local-win64-setup.exe`를 내려받습니다.
2. 실행하면 사용자 계정에 설치됩니다. 관리자 권한은 필요 없습니다.
   - 기본 설치 위치: `%LOCALAPPDATA%\Programs\Veyra`
   - 설치할 때 바탕화면 아이콘을 만들지 고를 수 있습니다.
3. 동영상 파일을 Veyra로 바로 열려면, 앱의 설정에서 파일 연결을 켠 뒤 Windows의 "기본 앱" 설정에서 Veyra를 고릅니다.

제거는 Windows의 "앱 설치 제거"에서 합니다. 제거하면 설치 폴더 안의 설정과 재생 목록도 함께 지워집니다.

> [!NOTE]
> - 이 설치 파일은 개인이 직접 빌드한 것이며, 원본 프로젝트의 공식 릴리스가 아닙니다. 코드 서명도 되어 있지 않아 Windows SmartScreen 경고가 나올 수 있습니다.
> - AI 화질 향상 런타임(NVIDIA DLSS·VSR·TrueHDR 등)은 원본 공식 2.2.3 패키지에서 가져와 포함했습니다.

> [!WARNING]
> `veyra-nrv[.]com`은 Veyra를 사칭하는 사이트입니다. 이 사이트에서 받은 실행 파일에 악성 코드가 들어 있었다는 신고가 있었습니다. 원본 Veyra는 [Likely7/Veyra-NRVideo 공식 Releases](https://github.com/Likely7/Veyra-NRVideo/releases)에서만 받으세요. 자세한 내용은 [원본 저장소의 공지(#264)](https://github.com/Likely7/Veyra-NRVideo/issues/264)를 참고하세요.

## 이 포크에서 바뀐 점

### 화면과 조작
- 홈 화면 없이 간편 재생 화면으로 시작합니다. 시작할 때의 로고 애니메이션과 후원 문구는 없앴습니다.
- 마지막 창 크기를 기억해서 다음에 그 크기로 엽니다.
- 파일을 열 때 마지막으로 연 폴더를 기억합니다.
- 파일을 여는 동안 "불러오는 중" 표시가 나옵니다.
- 하단 "더보기" 메뉴의 "소스 불러오기"를 "영상 열기"로 바꾸고, "미디어 URL 열기"는 없앴습니다.
- 메뉴 버튼을 다시 누르면 메뉴가 닫힙니다.
- 상단 도구 막대 왼쪽에 고정 핀을 추가했습니다. 켜 두면 도구 막대가 계속 보입니다.
- 전체 화면에서 Pro 화면이나 설정을 열어도 전체 화면이 유지됩니다.
- 설정 화면에서 Esc를 누르면 이전 화면으로 돌아갑니다.
- 눈에 잘 띄는 재생 버튼 아이콘으로 바꿨습니다.
- 시청 이력을 저장하지 않습니다. 이어보기, 최근 파일, 시작할 때 자동으로 이어서 재생하는 기능을 없앴습니다. 재생 목록에는 직접 추가한 파일만 저장합니다.
- 업데이트를 확인하지 않습니다. 원래 기능은 이 포크가 아닌 원본 저장소의 새 버전을 확인합니다. 새 버전은 이 저장소의 Releases에서 받습니다.

### 자막
- 같은 이름의 외부 자막 파일을 내장 자막보다 먼저 표시합니다.
- 한국어 SMI 자막(CP949)을 제대로 읽습니다.
- SRT 자막의 `<font>`, `<i>` 같은 태그가 글자로 보이지 않게 정리합니다.
- 자막 글꼴에 휴먼편지체를 추가했고, 자막 색상을 고를 수 있습니다.

### 재생
- NVIDIA 그래픽카드에서 AI 효과를 켠 경우, 동영상을 열면 원본 화면을 먼저 재생하고 AI 효과는 준비되는 대로 켭니다. 일부 설정에서는 기존 방식으로 엽니다.
- HDR 영상을 SDR 화면에서 볼 때의 밝기를 조절할 수 있습니다. 기본값은 130%이고 50~400% 사이에서 고릅니다.
- 시크바 미리보기 썸네일이 빨라졌습니다. 새 썸네일을 불러오는 동안 이전 썸네일을 계속 보여 줍니다.
- 시크바를 드래그하는 동안에는 키프레임 단위로 빠르게 이동하고, 손을 떼면 정확한 위치로 이동합니다.

## 단축키

| 키 | 동작 |
|---|---|
| Space | 재생 / 일시 정지 |
| ← / → | 10초 뒤로 / 앞으로 건너뛰기. 간격은 설정 → 재생 및 디코딩에서 3~60초로 바꿀 수 있습니다 |
| ↑ / ↓, 마우스 휠 | 볼륨 크게 / 작게 |
| M | 음소거 |
| F | 전체 화면 |
| 1 / 2 / 3 / 4 | 창 크기를 영상의 0.5배 / 1배 / 1.5배 / 2배로 |
| Ctrl+F5 | 화면 비율 모드 바꾸기 (비율 유지하며 꽉 채움 → 비율 무시 → 비율 유지) |
| PgUp / PgDown | 이전 / 다음 파일. 재생 목록의 끝에서는 같은 폴더의 파일로 이어집니다 |
| Del | 재생 중인 파일과 이름이 같은 다른 확장자 파일을 삭제하고 다른 파일 재생. 휴지통으로 옮기며, 휴지통을 쓰지 않는 드라이브와 네트워크 폴더에서는 바로 영구 삭제. 삭제 여부는 묻지 않습니다 |
| Ctrl+O | 파일 열기 |
| Ctrl+P | 재생 목록 |
| Ctrl+R | 화면 90° 회전 |
| B | 자막 켜기 / 끄기 |
| Z / X | 자막 싱크 당기기 / 늦추기 |
| T / Y | 첫째 / 둘째 자막 바꾸기 |
| V (누르고 있기) | 화질 향상 전 원본 보기 |
| F7 | 스크린숏 |
| Ctrl+L | 전체 화면 잠금 |
| Ctrl+Alt+F / S / N | 프레임 생성 / 초해상도 / 노이즈 제거 켜기·끄기 |
| Ctrl+Alt+C | 비교 보기 |

단축키는 설정의 "단축키" 항목에서 바꿀 수 있습니다.

## 시스템 요구 사항

- Windows 10 2004 이상(64비트), Windows 11 권장
- DirectX 12를 지원하는 GPU
- AI 화질 향상 기능은 GPU 종류(NVIDIA·AMD·Intel)와 세대에 따라 쓸 수 있는 기능이 다릅니다. 앱의 설정에서 지원 여부를 확인할 수 있습니다.

## 소스에서 빌드하기

Windows x64, Visual Studio 2022(MSVC), CMake 3.24 이상, Ninja, Qt 6.8.3이 필요합니다.

- 기준이 되는 빌드 절차는 [`.github/workflows/windows-build.yml`](.github/workflows/windows-build.yml)입니다.
- 자세한 빌드 옵션과 테스트 방법은 [`CLAUDE.md`](CLAUDE.md)와 [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md)를 참고하세요.
- 이 포크는 `VEYRA_ENABLE_REMOTEPLAY`, `VEYRA_ENABLE_XBOX`, `VEYRA_ENABLE_MOONLIGHT`를 모두 끈 상태(기본값)로 빌드합니다.
- 한국어 Windows에서는 MSVC 출력 인코딩 문제로 빌드가 실패할 수 있습니다. 설정과 빌드를 `chcp 65001`을 실행한 셸에서 하세요.
- 독점 SDK, 런타임 DLL, 모델 파일은 저장소에 넣지 않습니다. AI 기능을 시험하려면 원본 공식 패키지의 `runtime` 폴더를 빌드 결과 폴더에 복사하세요.

## 라이선스와 감사의 말

- 원본 코드는 [GPL-3.0](LICENSE)이며, GPL-3.0 제7조에 따른 SDK 연결 추가 허가가 있습니다([NOTICE.md](NOTICE.md)).
- 서드파티 구성 요소의 고지는 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)에 있습니다.
- Veyra는 [Likely7](https://github.com/Likely7)이 만들었습니다. 원본 프로젝트의 소개, 기능 설명, 커뮤니티 안내는 [원본 README](README_UPSTREAM.md)와 [원본 저장소](https://github.com/Likely7/Veyra-NRVideo)를 참고하세요.
