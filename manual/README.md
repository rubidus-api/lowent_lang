# Lowent 매뉴얼 · Lowent Manual

Lowent 를 처음부터 끝까지 설명하는 책 형식의 매뉴얼이다. 언어 편, 표준 라이브러리 편(제9부와 부록 E 의 모듈 쪽), 근거 편(제10부 --- 무엇이
증명되었고 무엇이 아닌가)이 한 권에 들어 있다. 한국어판(원본)과 영어판이 같은 장 차례와 같은 예제를 나누어 쓴다.

A book-form manual that explains Lowent from start to finish: the language, the standard library (Part IX and the per-module pages of Appendix E) and the
grounds (Part X --- what has been proven and what has not), in one volume. The Korean edition (original) and the English edition share one chapter order and
one set of examples.

## 폴더 · Layout

| 폴더 · folder | 무엇 · what |
|---|---|
| [`../ko/manual/`](../ko/manual/) · [`../en/manual/`](../en/manual/) | 웹 판 — 사이트는 언어가 먼저다(2026-12-10) · web editions — the site puts the language first |
| `html-ko/` · `html-en/` | 옛 주소의 넘김 쪽 — 새 자리로 보낸다 · redirect pages for the old addresses |
| [`../fonts/`](../fonts/) | 웹 판 · 명세 웹 판 · 첫 화면이 함께 쓰는 글꼴(쓰인 글자만 남긴 것) · web fonts shared by both manual editions, the specification and the home page |
| [`examples/`](examples/) | 책에 실린 `.low` 예제 · the examples printed in the book |
| `pdf-ko/` · `pdf-en/` | PDF 판 — 저장소에는 없다. 릴리스마다 릴리스 파일로 올린다 · PDF editions — not kept in the repository; attached to each release |

웹 판과 PDF 는 원고(Typst)에서 만든 **생성물**이다. 원고와 짓기 도구는 비공개 저장소에 둔다(2026-11-27) --- 공개하는 것은 결과물(웹 판 · PDF)과
예제다. Markdown 판은 더 내지 않는다.
The web editions and the PDFs are generated from the manuscript (Typst). The manuscript and the build tools are kept in the private repository
(2026-11-27); what is published is the result (web editions, PDFs) and the examples. There is no Markdown edition any more.

## 예제는 실제로 돌린 것이다 · Every example is run

[`examples/`](examples/) 의 `.low` 파일마다 첫머리에 무엇을 해야 하는지 적혀 있다(`rem run:` · `rem trap:` · `rem expect:` · `rem test` …).
짓기 도구가 파일마다 그 약속을 확인하고 --- 실행되는 예제는 VM 과 네이티브 빌드가 같은 답을 내는지까지 --- 책은 그 출력을 그대로 싣는다.

Each `.low` file under `examples/` states at its top what must happen. The build checks it --- for running examples, that the VM and a native
build agree --- and the book prints the captured output as is.

## 발행 · Publishing

- **웹 · GitHub Pages**: `gh-pages` 가지를 내보낸다. 그 가지에는 웹 판(HTML)만 있고, 릴리스 때만 커밋 하나로 갈아 끼운다.
  Pages serves the `gh-pages` branch: the web editions (HTML) only, replaced by one commit at each release.
- **PDF 와 문서 묶음**: 릴리스마다 GitHub 릴리스에 PDF 두 판과 언어별 문서 묶음 ZIP(웹 판 · 글꼴 · 예제 · 라이선스)을 올린다. 웹 판의 「PDF」는 그
  파일을 바로 가리킨다. Each release carries the two PDFs and a document ZIP per language (web edition, fonts, examples, licences); the web
  edition's "PDF" links that release file.

## 라이선스 · License

본문은 CC BY-NC-SA 4.0, 예제는 MIT 다. [`LICENSE-NOTICE.md`](LICENSE-NOTICE.md) 를 본다.
Text under CC BY-NC-SA 4.0; examples under MIT. See [`LICENSE-NOTICE.md`](LICENSE-NOTICE.md).
