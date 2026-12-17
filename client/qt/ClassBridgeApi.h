#pragma once
#include <QtGlobal>

#if defined(Q_OS_WIN)
# if defined(CLASSBRIDGE_TRANSPORT_BUILD)
#  define CLASSBRIDGE_TRANSPORT_API __declspec(dllexport)
# else
#  define CLASSBRIDGE_TRANSPORT_API __declspec(dllimport)
# endif
#else
# define CLASSBRIDGE_TRANSPORT_API
#endif
