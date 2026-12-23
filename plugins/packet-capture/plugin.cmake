addPluginLibrary(${pluginName} "${pluginFolder}")
target_link_libraries(${pluginTarget} PRIVATE ws2_32)
