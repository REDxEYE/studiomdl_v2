cmake_minimum_required(VERSION 3.22)
project(datamodel)

set(CMAKE_CXX_STANDARD 23)
if (CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(PLATFORM_DEFINES COMPILER_MSVC64 COMPILER_MSVC)
elseif (CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(PLATFORM_DEFINES COMPILER_MSVC32 COMPILER_MSVC _X86_)
endif ()

add_library(datamodel
        datamodel.cpp
        dependencygraph.cpp
        dmattribute.cpp
        dmconnect.cpp
        dmelement.cpp
        dmelementdictionary.cpp
        dmelementfactoryhelper.cpp
        DmElementFramework.cpp
        dmserializerbinary.cpp
        dmserializerkeyvalues.cpp
        dmserializerkeyvalues2.cpp
        notifymanager.cpp
        )

target_include_directories(datamodel PUBLIC ../../../include)
target_include_directories(datamodel PRIVATE ../../../include/datamodel)
target_compile_definitions(datamodel PRIVATE -DSTATIC_TIER0)
# dmconnect.cpp initializes the serializers (g_pDmSerializers); the two static libraries depend on each other
target_link_libraries(datamodel PRIVATE dmserializers)