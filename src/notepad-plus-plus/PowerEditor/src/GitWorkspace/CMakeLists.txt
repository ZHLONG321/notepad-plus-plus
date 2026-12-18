set_property(DIRECTORY PROPERTY INCLUDE_DIRECTORIES "")

add_library(GitWorkspace MODULE
	GitRepository.cpp
	GitWorkspacePage.cpp
	GitDrawing.cpp
	GitChanges.cpp
	GitMergeDialog.cpp
	GitStashDialog.cpp
	GitHistoryDialog.cpp
	GitRemoteDialog.cpp
	GitBranchDialog.cpp
	GitDiffPage.cpp
	GitPlugin.cpp
	GitWorkspace.rc
	../MISC/Process/CapturedProcess.cpp
	../TinyXml/tinystr.cpp
	../TinyXml/tinyxml.cpp
	../TinyXml/tinyxmlerror.cpp
	../TinyXml/tinyxmlparser.cpp
)

target_include_directories(GitWorkspace PRIVATE
	.
	..
	../MISC/Common
	../MISC/PluginsManager
	../../../scintilla/include
)
target_link_libraries(GitWorkspace PRIVATE comctl32 gdiplus imm32 msimg32 ole32 shell32 shlwapi uuid uxtheme)
set_target_properties(GitWorkspace PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED YES
	PREFIX ""
)

if(MSVC)
	set_source_files_properties(GitWorkspacePage.cpp PROPERTIES COMPILE_FLAGS "/bigobj")
endif()

if(CMAKE_CONFIGURATION_TYPES)
	set(plugin_runtime_dir "${CMAKE_BINARY_DIR}/$<CONFIG>")
else()
	set(plugin_runtime_dir "${CMAKE_BINARY_DIR}")
endif()
set_target_properties(GitWorkspace PROPERTIES
	LIBRARY_OUTPUT_DIRECTORY "${plugin_runtime_dir}/plugins/GitWorkspace"
)
if(portable_runtime_dir)
	set_target_properties(GitWorkspace PROPERTIES
		LIBRARY_OUTPUT_DIRECTORY_RELEASE "${portable_runtime_dir}/plugins/GitWorkspace"
	)
endif()
