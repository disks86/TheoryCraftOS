# The exports of msvcr80.dll that Wine's msvcr80.spec has as "@ stub", with the functions of tcos_printf.c, tcos_conio.c, tcos_mbcs.c, tcos_misc.c and
# tcos_cxx.c that implement them (scripts/gen-msvcp-def.py merges them; a stub without a line here is an error).
@ cdecl -arch=win32 ?_Name_base@type_info@@CAPBDPBV1@PAU__type_info_node@@@Z(ptr ptr) type_info_Name_base
@ cdecl -arch=win64 ?_Name_base@type_info@@CAPEBDPEBV1@PEAU__type_info_node@@@Z(ptr ptr) type_info_Name_base
@ cdecl -arch=win32 ?_Name_base_internal@type_info@@CAPBDPBV1@PAU__type_info_node@@@Z(ptr ptr) type_info_Name_base_internal
@ cdecl -arch=win64 ?_Name_base_internal@type_info@@CAPEBDPEBV1@PEAU__type_info_node@@@Z(ptr ptr) type_info_Name_base_internal
@ cdecl -arch=win32 ?_Type_info_dtor@type_info@@CAXPAV1@@Z(ptr) type_info_Type_info_dtor
@ cdecl -arch=win64 ?_Type_info_dtor@type_info@@CAXPEAV1@@Z(ptr) type_info_Type_info_dtor
@ cdecl -arch=win32 ?_Type_info_dtor_internal@type_info@@CAXPAV1@@Z(ptr) type_info_Type_info_dtor_internal
@ cdecl -arch=win64 ?_Type_info_dtor_internal@type_info@@CAXPEAV1@@Z(ptr) type_info_Type_info_dtor_internal
@ cdecl -arch=win32 ?_ValidateExecute@@YAHP6GHXZ@Z(ptr) _ValidateExecute
@ cdecl -arch=win64 ?_ValidateExecute@@YAHP6A_JXZ@Z(ptr) _ValidateExecute
@ cdecl -arch=win32 ?_ValidateRead@@YAHPBXI@Z(ptr long) _ValidateRead
@ cdecl -arch=win64 ?_ValidateRead@@YAHPEBXI@Z(ptr long) _ValidateRead
@ cdecl -arch=win32 ?_ValidateWrite@@YAHPAXI@Z(ptr long) _ValidateWrite
@ cdecl -arch=win64 ?_ValidateWrite@@YAHPEAXI@Z(ptr long) _ValidateWrite
@ cdecl ?_inconsistency@@YAXXZ() _inconsistency
@ cdecl -arch=win32 ?_set_new_handler@@YAP6AHI@ZH@Z(long) _set_new_handler_zero
@ cdecl -arch=win64 ?_set_new_handler@@YAP6AH_K@ZH@Z(long) _set_new_handler_zero
@ cdecl -arch=win32 ?_set_se_translator@@YAP6AXIPAU_EXCEPTION_POINTERS@@@ZH@Z(long) _set_se_translator_zero
@ cdecl -arch=win64 ?_set_se_translator@@YAP6AXIPEAU_EXCEPTION_POINTERS@@@ZH@Z(long) _set_se_translator_zero
@ thiscall -arch=i386 ?_type_info_dtor_internal_method@type_info@@QAEXXZ(ptr) type_info_dtor_internal_method
@ cdecl -arch=win64 ?_type_info_dtor_internal_method@type_info@@QEAAXXZ(ptr) type_info_dtor_internal_method
@ cdecl ?set_terminate@@YAP6AXXZH@Z(long) set_terminate_zero
@ cdecl ?set_unexpected@@YAP6AXXZH@Z(long) set_unexpected_zero
@ stdcall -arch=i386 @_calloc_crt@8(long long) @tcos_calloc_crt@8
@ cdecl -arch=win64 @_calloc_crt@8(long long) tcos_calloc_crt
@ stdcall -arch=i386 @_realloc_crt@8(ptr long) @tcos_realloc_crt@8
@ cdecl -arch=win64 @_realloc_crt@8(ptr long) tcos_realloc_crt
@ cdecl -arch=win64 _GetImageBase()
@ cdecl -arch=win64 _GetThrowImageBase()
@ cdecl -arch=i386 _NLG_Dispatch2() tcos_NLG_Dispatch2
@ cdecl -arch=win64 __NLG_Dispatch2() tcos_NLG_Dispatch2
@ cdecl -arch=i386 _NLG_Return() tcos_NLG_Return
@ cdecl -arch=i386 _NLG_Return2() tcos_NLG_Return2
@ cdecl -arch=win64 __NLG_Return2() tcos_NLG_Return2
@ cdecl -arch=win64 _SetImageBase(long)
@ cdecl -arch=win64 _SetThrowImageBase(long)
@ cdecl __BuildCatchObject(ptr ptr ptr ptr)
@ cdecl __BuildCatchObjectHelper(ptr ptr ptr ptr)
@ stdcall __CxxCallUnwindDelDtor(ptr ptr)
@ stdcall __CxxCallUnwindDtor(ptr ptr)
@ stdcall __CxxCallUnwindStdDelDtor(ptr ptr)
@ stdcall __CxxCallUnwindVecDtor(ptr ptr long long ptr)
@ cdecl __FrameUnwindFilter(ptr)
@ cdecl __TypeMatch(ptr ptr ptr)
@ stdcall -arch=i386 ___fls_getvalue@4(long) tcos_fls_getvalue
@ cdecl -arch=x86_64 __fls_getvalue(long) tcos_fls_getvalue
@ stdcall -arch=i386 ___fls_setvalue@8(long ptr) tcos_fls_setvalue
@ cdecl -arch=x86_64 __fls_setvalue(long ptr) tcos_fls_setvalue
@ cdecl __get_app_type()
@ cdecl __get_flsindex()
@ cdecl __get_tlsindex()
@ cdecl __p__mbcasemap()
@ cdecl __p__osplatform()
@ cdecl __report_gsfailure()
@ cdecl __set_flsgetvalue()
@ cdecl __unDNameHelper(ptr str long long)
@ cdecl __wcsncnt(wstr long)
@ cdecl _cgets_s(ptr long ptr)
@ cdecl _cgetws(ptr)
@ cdecl _cgetws_s(ptr long ptr)
@ varargs _cprintf_p(str)
@ varargs _cprintf_p_l(str ptr)
@ varargs _cprintf_s(str)
@ varargs _cprintf_s_l(str ptr)
@ varargs _cwprintf_p(wstr)
@ varargs _cwprintf_p_l(wstr ptr)
@ varargs _cwprintf_s(wstr)
@ varargs _cwprintf_s_l(wstr ptr)
@ cdecl _dosmaperr(long)
@ cdecl _findfirst32i64(str ptr)
@ cdecl _findnext32i64(long ptr)
@ cdecl _freea(ptr)
@ cdecl _freea_s(ptr)
@ stdcall _freefls(ptr)
@ cdecl _get_amblksiz(ptr)
@ cdecl _get_winver(ptr)
@ cdecl _getdcwd_nolock(long ptr long)
@ cdecl _getsystime(ptr)
@ cdecl _getws_s(ptr long)
@ cdecl _heapused(ptr ptr)
@ cdecl _initptd(ptr ptr)
@ cdecl -arch=i386 _inp(long)
@ cdecl -arch=i386 _inpd(long)
@ cdecl -arch=i386 _inpw(long)
@ cdecl _invoke_watson(wstr wstr wstr long long)
@ cdecl _ismbbalnum(long)
@ cdecl _ismbbalnum_l(long ptr)
@ cdecl _ismbbalpha(long)
@ cdecl _ismbbalpha_l(long ptr)
@ cdecl _ismbbgraph(long)
@ cdecl _ismbbgraph_l(long ptr)
@ cdecl _ismbbkalnum(long)
@ cdecl _ismbbkalnum_l(long ptr)
@ cdecl _ismbbkprint(long)
@ cdecl _ismbbkprint_l(long ptr)
@ cdecl _ismbbkpunct(long)
@ cdecl _ismbbkpunct_l(long ptr)
@ cdecl _ismbbprint(long)
@ cdecl _ismbbprint_l(long ptr)
@ cdecl _ismbbpunct(long)
@ cdecl _ismbbpunct_l(long ptr)
@ cdecl _iswcsym_l(long ptr)
@ cdecl _iswcsymf_l(long ptr)
@ cdecl _lsearch_s(ptr ptr ptr long ptr ptr)
@ cdecl _mbsnbset_s(ptr long long long)
@ cdecl _mbsnbset_s_l(ptr long long long ptr)
@ cdecl _mbsncat_s(ptr long str long)
@ cdecl _mbsncat_s_l(ptr long str long ptr)
@ cdecl _mbsncoll(str str long)
@ cdecl _mbsncoll_l(str str long ptr)
@ cdecl _mbsnicoll(str str long)
@ cdecl _mbsnicoll_l(str str long ptr)
@ cdecl _mbsninc_l(str long ptr)
@ cdecl _mbsnset_s(ptr long long long)
@ cdecl _mbsnset_s_l(ptr long long long ptr)
@ cdecl _mbsset_s(ptr long long)
@ cdecl _mbsset_s_l(ptr long long ptr)
@ cdecl _mbsstr_l(str str ptr)
@ cdecl _mbstrnlen(str long)
@ cdecl _mbstrnlen_l(str long ptr)
@ cdecl -arch=i386 _outp(long long)
@ cdecl -arch=i386 _outpd(long long)
@ cdecl -arch=i386 _outpw(long long)
@ varargs _printf_l(str ptr)
@ varargs _printf_p(str)
@ varargs _printf_p_l(str ptr)
@ varargs _printf_s_l(str ptr)
@ cdecl _recalloc_crt(ptr long long)
@ cdecl _set_amblksiz(long)
@ cdecl _set_malloc_crt_max_wait(long)
@ cdecl _setsystime(ptr long)
@ cdecl _strerror_s(ptr long str)
@ cdecl _strset_s(ptr long long)
@ cdecl _umask_s(long ptr)
@ cdecl _vcprintf_p(str ptr)
@ cdecl _vcprintf_p_l(str ptr ptr)
@ cdecl _vcprintf_s(str ptr)
@ cdecl _vcprintf_s_l(str ptr ptr)
@ cdecl _vcwprintf_p(wstr ptr)
@ cdecl _vcwprintf_p_l(wstr ptr ptr)
@ cdecl _vcwprintf_s(wstr ptr)
@ cdecl _vcwprintf_s_l(wstr ptr ptr)
@ cdecl _vprintf_l(str ptr ptr)
@ cdecl _vprintf_p(str ptr)
@ cdecl _vprintf_p_l(str ptr ptr)
@ cdecl _vprintf_s_l(str ptr ptr)
@ cdecl _vwprintf_p(wstr ptr)
@ cdecl _vwprintf_p_l(wstr ptr ptr)
@ cdecl _vwprintf_s_l(wstr ptr ptr)
@ cdecl _wfindfirst32i64(wstr ptr)
@ cdecl _wfindnext32i64(long ptr)
@ cdecl _wgetdcwd_nolock(long ptr long)
@ varargs _wprintf_p(wstr)
@ varargs _wprintf_p_l(wstr ptr)
@ varargs _wprintf_s_l(wstr ptr)
