# 单元测试 CMake 配置
add_executable(unit_tests
    ModelManagerTest.cpp
    LlamaCppEngineTest.cpp
    LlamaSseClientTest.cpp
    SelectionTranslateTest.cpp
    DictEngineTest.cpp
    DictFormatterTest.cpp
    MarkdownFormatterTest.cpp
    HtmlExporterTest.cpp
    EpubExporterTest.cpp
    VersionCheckerTest.cpp
    DocumentPipelineTest.cpp
    I18nTest.cpp
    AsrEngineTest.cpp
    ${CMAKE_SOURCE_DIR}/src/core/Logger.cpp
    ${CMAKE_SOURCE_DIR}/src/core/Config.cpp
    ${CMAKE_SOURCE_DIR}/src/core/I18n.cpp
    ${CMAKE_SOURCE_DIR}/src/core/AppVersion.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ClipboardHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/core/WinUIAutomationHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/core/WinMediaOcrHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ScreenTextExtractor.cpp
    ${CMAKE_SOURCE_DIR}/src/core/llama/LlamaClient.cpp
    ${CMAKE_SOURCE_DIR}/src/core/llama/LlamaServer.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ModelManager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/Downloader.cpp
    ${CMAKE_SOURCE_DIR}/src/core/WinTtsHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/core/SelectionService.cpp
    ${CMAKE_SOURCE_DIR}/src/core/dict/DictFormatter.cpp
    ${CMAKE_SOURCE_DIR}/src/core/dict/DictEngine.cpp
    ${CMAKE_SOURCE_DIR}/src/core/markdown/MarkdownFormatter.cpp
    ${CMAKE_SOURCE_DIR}/src/core/markdown/HtmlExporter.cpp
    ${CMAKE_SOURCE_DIR}/src/core/markdown/EpubExporter.cpp
    ${CMAKE_SOURCE_DIR}/src/core/PlatformHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/core/pdf/PdfHelper.cpp
    ${CMAKE_SOURCE_DIR}/src/core/document/DocumentPipeline.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/AudioCaptureService.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/AudioFileDecoder.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/AudioPlayerService.cpp
    ${CMAKE_SOURCE_DIR}/src/core/subtitle/LiveSubtitleService.cpp
    ${CMAKE_SOURCE_DIR}/src/core/VersionChecker.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/LlamaCppTranslationEngine.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/DocLayoutEngine.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/SenseVoiceAsrEngine.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/CohereAsrEngine.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/SileroVadEngine.cpp
)

# 确保编译测试前已构建 llama-server 可执行程序
add_dependencies(unit_tests llama-server)

target_include_directories(unit_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/include
    ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/common
    ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/tools/mtmd
    ${CMAKE_SOURCE_DIR}/third_party/wxWidgets/3rdparty/catch/single_include
)

target_link_libraries(unit_tests PRIVATE
    wx::core
    wx::base
    wx::net
    llama
    llama-common
    cpp-httplib
    mtmd
    onnxruntime
    pdfium
)

if(TARGET wxzlib)
    target_include_directories(unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party/wxWidgets/src/zlib)
    target_link_libraries(unit_tests PRIVATE wxzlib)
else()
    find_package(ZLIB REQUIRED)
    target_link_libraries(unit_tests PRIVATE ZLIB::ZLIB)
endif()

if(WIN32)
    target_link_libraries(unit_tests PRIVATE ole32 oleaut32 windowsapp mfplat mfreadwrite mfuuid winmm)
    add_custom_command(TARGET unit_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DDEST_DIR=$<TARGET_FILE_DIR:unit_tests>
            "-DDLLS=$<TARGET_RUNTIME_DLLS:unit_tests>;${ORT_BIN};${PDFIUM_BIN}"
            -P "${CMAKE_SOURCE_DIR}/cmake/copy_runtime_deps.cmake"
    )
elseif(APPLE)
    set_source_files_properties(
        ${CMAKE_SOURCE_DIR}/src/core/SelectionService.cpp
        ${CMAKE_SOURCE_DIR}/src/core/ClipboardHelper.cpp
        ${CMAKE_SOURCE_DIR}/src/core/WinUIAutomationHelper.cpp
        ${CMAKE_SOURCE_DIR}/src/core/AppVersion.cpp
        ${CMAKE_SOURCE_DIR}/src/core/PlatformHelper.cpp
        PROPERTIES COMPILE_FLAGS "-x objective-c++"
    )
    set_source_files_properties(
        ${CMAKE_SOURCE_DIR}/src/core/WinTtsHelper.cpp
        ${CMAKE_SOURCE_DIR}/src/core/audio/AudioCaptureService.cpp
        ${CMAKE_SOURCE_DIR}/src/core/audio/AudioFileDecoder.cpp
        ${CMAKE_SOURCE_DIR}/src/core/audio/AudioPlayerService.cpp
        PROPERTIES COMPILE_FLAGS "-x objective-c++ -fobjc-arc"
    )
    target_link_libraries(unit_tests PRIVATE
        "-framework Cocoa"
        "-framework ApplicationServices"
        "-framework Carbon"
        "-framework AVFoundation"
        "-framework AudioToolbox"
        "-framework ScreenCaptureKit"
        "-framework CoreMedia"
    )
    set_target_properties(unit_tests PROPERTIES
        BUILD_RPATH "${PDFIUM_LIB_DIR};${ORT_LIB_DIR}"
    )
endif()

add_test(NAME CoreAndEngineTests COMMAND unit_tests)
