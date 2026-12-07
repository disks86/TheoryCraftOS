# The exports of msvcp80.dll that Wine's msvcp80.spec has as "@ stub" or comments out ("# extern"), with the functions and variables of
# tcos_facets.inc, tcos_ios.inc, tcos_exception.inc, tcos_misc.inc and Wine's sources that implement them (scripts/gen-msvcp-def.py merges them).
@ cdecl -arch=win32 ??$?5MGU?$char_traits@G@std@@@std@@YAAAV?$basic_istream@GU?$char_traits@G@std@@@0@AAV10@AAV?$complex@M@0@@Z basic_istream_wchar_read_complex_float
@ cdecl -arch=win64 ??$?5MGU?$char_traits@G@std@@@std@@YAAEAV?$basic_istream@GU?$char_traits@G@std@@@0@AEAV10@AEAV?$complex@M@0@@Z basic_istream_wchar_read_complex_float
@ cdecl -arch=win32 ??$?5M_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AAV10@AAV?$complex@M@0@@Z basic_istream_wchar_read_complex_float
@ cdecl -arch=win64 ??$?5M_WU?$char_traits@_W@std@@@std@@YAAEAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AEAV10@AEAV?$complex@M@0@@Z basic_istream_wchar_read_complex_float
@ cdecl -arch=win32 ??$?5NGU?$char_traits@G@std@@@std@@YAAAV?$basic_istream@GU?$char_traits@G@std@@@0@AAV10@AAV?$complex@N@0@@Z basic_istream_wchar_read_complex_double
@ cdecl -arch=win64 ??$?5NGU?$char_traits@G@std@@@std@@YAAEAV?$basic_istream@GU?$char_traits@G@std@@@0@AEAV10@AEAV?$complex@N@0@@Z basic_istream_wchar_read_complex_double
@ cdecl -arch=win32 ??$?5N_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AAV10@AAV?$complex@N@0@@Z basic_istream_wchar_read_complex_double
@ cdecl -arch=win64 ??$?5N_WU?$char_traits@_W@std@@@std@@YAAEAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AEAV10@AEAV?$complex@N@0@@Z basic_istream_wchar_read_complex_double
@ cdecl -arch=win32 ??$?5OGU?$char_traits@G@std@@@std@@YAAAV?$basic_istream@GU?$char_traits@G@std@@@0@AAV10@AAV?$complex@O@0@@Z basic_istream_wchar_read_complex_ldouble
@ cdecl -arch=win64 ??$?5OGU?$char_traits@G@std@@@std@@YAAEAV?$basic_istream@GU?$char_traits@G@std@@@0@AEAV10@AEAV?$complex@O@0@@Z basic_istream_wchar_read_complex_ldouble
@ cdecl -arch=win32 ??$?5O_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AAV10@AAV?$complex@O@0@@Z basic_istream_wchar_read_complex_ldouble
@ cdecl -arch=win64 ??$?5O_WU?$char_traits@_W@std@@@std@@YAAEAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AEAV10@AEAV?$complex@O@0@@Z basic_istream_wchar_read_complex_ldouble
@ cdecl -arch=win32 ??$?6MGU?$char_traits@G@std@@@std@@YAAAV?$basic_ostream@GU?$char_traits@G@std@@@0@AAV10@ABV?$complex@M@0@@Z basic_ostream_short_print_complex_float
@ cdecl -arch=win64 ??$?6MGU?$char_traits@G@std@@@std@@YAAEAV?$basic_ostream@GU?$char_traits@G@std@@@0@AEAV10@AEBV?$complex@M@0@@Z basic_ostream_short_print_complex_float
@ cdecl -arch=win32 ??$?6M_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_ostream@_WU?$char_traits@_W@std@@@0@AAV10@ABV?$complex@M@0@@Z basic_ostream_wchar_print_complex_float
@ cdecl -arch=win64 ??$?6M_WU?$char_traits@_W@std@@@std@@YAAEAV?$basic_ostream@_WU?$char_traits@_W@std@@@0@AEAV10@AEBV?$complex@M@0@@Z basic_ostream_wchar_print_complex_float
@ cdecl -arch=win32 ??$?6NGU?$char_traits@G@std@@@std@@YAAAV?$basic_ostream@GU?$char_traits@G@std@@@0@AAV10@ABV?$complex@N@0@@Z basic_ostream_short_print_complex_double
@ cdecl -arch=win64 ??$?6NGU?$char_traits@G@std@@@std@@YAAEAV?$basic_ostream@GU?$char_traits@G@std@@@0@AEAV10@AEBV?$complex@N@0@@Z basic_ostream_short_print_complex_double
@ cdecl -arch=win32 ??$?6N_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_ostream@_WU?$char_traits@_W@std@@@0@AAV10@ABV?$complex@N@0@@Z basic_ostream_wchar_print_complex_double
@ cdecl -arch=win64 ??$?6N_WU?$char_traits@_W@std@@@std@@YAAEAV?$basic_ostream@_WU?$char_traits@_W@std@@@0@AEAV10@AEBV?$complex@N@0@@Z basic_ostream_wchar_print_complex_double
@ cdecl -arch=win32 ??$?6OGU?$char_traits@G@std@@@std@@YAAAV?$basic_ostream@GU?$char_traits@G@std@@@0@AAV10@ABV?$complex@O@0@@Z basic_ostream_short_print_complex_ldouble
@ cdecl -arch=win64 ??$?6OGU?$char_traits@G@std@@@std@@YAAEAV?$basic_ostream@GU?$char_traits@G@std@@@0@AEAV10@AEBV?$complex@O@0@@Z basic_ostream_short_print_complex_ldouble
@ cdecl -arch=win32 ??$?6O_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_ostream@_WU?$char_traits@_W@std@@@0@AAV10@ABV?$complex@O@0@@Z basic_ostream_wchar_print_complex_ldouble
@ cdecl -arch=win64 ??$?6O_WU?$char_traits@_W@std@@@std@@YAAEAV?$basic_ostream@_WU?$char_traits@_W@std@@@0@AEAV10@AEBV?$complex@O@0@@Z basic_ostream_wchar_print_complex_ldouble
@ thiscall -arch=i386 ??0?$_Mpunct@D@std@@IAE@PBDI_N@Z mpunct_ctor_name_old_char
@ cdecl -arch=win64 ??0?$_Mpunct@D@std@@IEAA@PEBD_K_N@Z mpunct_ctor_name_old_char
@ thiscall -arch=i386 ??0?$_Mpunct@D@std@@QAE@ABV_Locinfo@1@I_N@Z mpunct_ctor_locinfo_old_char
@ cdecl -arch=win64 ??0?$_Mpunct@D@std@@QEAA@AEBV_Locinfo@1@_K_N@Z mpunct_ctor_locinfo_old_char
@ thiscall -arch=i386 ??0?$_Mpunct@D@std@@QAE@I_N@Z mpunct_ctor_refs_char
@ cdecl -arch=win64 ??0?$_Mpunct@D@std@@QEAA@_K_N@Z mpunct_ctor_refs_char
@ thiscall -arch=i386 ??0?$_Mpunct@G@std@@IAE@PBDI_N@Z mpunct_ctor_name_old_short
@ cdecl -arch=win64 ??0?$_Mpunct@G@std@@IEAA@PEBD_K_N@Z mpunct_ctor_name_old_short
@ thiscall -arch=i386 ??0?$_Mpunct@G@std@@QAE@ABV_Locinfo@1@I_N@Z mpunct_ctor_locinfo_old_short
@ cdecl -arch=win64 ??0?$_Mpunct@G@std@@QEAA@AEBV_Locinfo@1@_K_N@Z mpunct_ctor_locinfo_old_short
@ thiscall -arch=i386 ??0?$_Mpunct@G@std@@QAE@I_N@Z mpunct_ctor_refs_short
@ cdecl -arch=win64 ??0?$_Mpunct@G@std@@QEAA@_K_N@Z mpunct_ctor_refs_short
@ thiscall -arch=i386 ??0?$_Mpunct@_W@std@@IAE@PBDI_N@Z mpunct_ctor_name_old_wchar
@ cdecl -arch=win64 ??0?$_Mpunct@_W@std@@IEAA@PEBD_K_N@Z mpunct_ctor_name_old_wchar
@ thiscall -arch=i386 ??0?$_Mpunct@_W@std@@QAE@ABV_Locinfo@1@I_N@Z mpunct_ctor_locinfo_old_wchar
@ cdecl -arch=win64 ??0?$_Mpunct@_W@std@@QEAA@AEBV_Locinfo@1@_K_N@Z mpunct_ctor_locinfo_old_wchar
@ thiscall -arch=i386 ??0?$_Mpunct@_W@std@@QAE@I_N@Z mpunct_ctor_refs_wchar
@ cdecl -arch=win64 ??0?$_Mpunct@_W@std@@QEAA@_K_N@Z mpunct_ctor_refs_wchar
@ thiscall -arch=i386 ??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@W4_Uninitialized@1@@Z basic_ostream_char_ctor_uninitialized_old
@ cdecl -arch=win64 ??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAA@W4_Uninitialized@1@@Z basic_ostream_char_ctor_uninitialized_old
@ thiscall -arch=i386 ??0?$basic_ostream@GU?$char_traits@G@std@@@std@@QAE@W4_Uninitialized@1@@Z basic_ostream_short_ctor_uninitialized_old
@ cdecl -arch=win64 ??0?$basic_ostream@GU?$char_traits@G@std@@@std@@QEAA@W4_Uninitialized@1@@Z basic_ostream_short_ctor_uninitialized_old
@ thiscall -arch=i386 ??0?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QAE@W4_Uninitialized@1@@Z basic_ostream_wchar_ctor_uninitialized_old
@ cdecl -arch=win64 ??0?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QEAA@W4_Uninitialized@1@@Z basic_ostream_wchar_ctor_uninitialized_old
@ thiscall -arch=i386 ??0?$messages@D@std@@IAE@PBDI@Z messages_ctor_name_char
@ cdecl -arch=win64 ??0?$messages@D@std@@IEAA@PEBD_K@Z messages_ctor_name_char
@ thiscall -arch=i386 ??0?$messages@D@std@@QAE@ABV_Locinfo@1@I@Z messages_ctor_locinfo_char
@ cdecl -arch=win64 ??0?$messages@D@std@@QEAA@AEBV_Locinfo@1@_K@Z messages_ctor_locinfo_char
@ thiscall -arch=i386 ??0?$messages@D@std@@QAE@I@Z messages_ctor_refs_char
@ cdecl -arch=win64 ??0?$messages@D@std@@QEAA@_K@Z messages_ctor_refs_char
@ thiscall -arch=i386 ??0?$messages@G@std@@IAE@PBDI@Z messages_ctor_name_short
@ cdecl -arch=win64 ??0?$messages@G@std@@IEAA@PEBD_K@Z messages_ctor_name_short
@ thiscall -arch=i386 ??0?$messages@G@std@@QAE@ABV_Locinfo@1@I@Z messages_ctor_locinfo_short
@ cdecl -arch=win64 ??0?$messages@G@std@@QEAA@AEBV_Locinfo@1@_K@Z messages_ctor_locinfo_short
@ thiscall -arch=i386 ??0?$messages@G@std@@QAE@I@Z messages_ctor_refs_short
@ cdecl -arch=win64 ??0?$messages@G@std@@QEAA@_K@Z messages_ctor_refs_short
@ thiscall -arch=i386 ??0?$messages@_W@std@@IAE@PBDI@Z messages_ctor_name_wchar
@ cdecl -arch=win64 ??0?$messages@_W@std@@IEAA@PEBD_K@Z messages_ctor_name_wchar
@ thiscall -arch=i386 ??0?$messages@_W@std@@QAE@ABV_Locinfo@1@I@Z messages_ctor_locinfo_wchar
@ cdecl -arch=win64 ??0?$messages@_W@std@@QEAA@AEBV_Locinfo@1@_K@Z messages_ctor_locinfo_wchar
@ thiscall -arch=i386 ??0?$messages@_W@std@@QAE@I@Z messages_ctor_refs_wchar
@ cdecl -arch=win64 ??0?$messages@_W@std@@QEAA@_K@Z messages_ctor_refs_wchar
@ thiscall -arch=i386 ??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z money_get_ctor_locinfo_char
@ cdecl -arch=win64 ??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z money_get_ctor_locinfo_char
@ thiscall -arch=i386 ??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@I@Z money_get_ctor_refs_char
@ cdecl -arch=win64 ??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAA@_K@Z money_get_ctor_refs_char
@ thiscall -arch=i386 ??0?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z money_get_ctor_locinfo_short
@ cdecl -arch=win64 ??0?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z money_get_ctor_locinfo_short
@ thiscall -arch=i386 ??0?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@I@Z money_get_ctor_refs_short
@ cdecl -arch=win64 ??0?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAA@_K@Z money_get_ctor_refs_short
@ thiscall -arch=i386 ??0?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z money_get_ctor_locinfo_wchar
@ cdecl -arch=win64 ??0?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z money_get_ctor_locinfo_wchar
@ thiscall -arch=i386 ??0?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QAE@I@Z money_get_ctor_refs_wchar
@ cdecl -arch=win64 ??0?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEAA@_K@Z money_get_ctor_refs_wchar
@ thiscall -arch=i386 ??0?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z money_put_ctor_locinfo_char
@ cdecl -arch=win64 ??0?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z money_put_ctor_locinfo_char
@ thiscall -arch=i386 ??0?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@I@Z money_put_ctor_refs_char
@ cdecl -arch=win64 ??0?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAA@_K@Z money_put_ctor_refs_char
@ thiscall -arch=i386 ??0?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z money_put_ctor_locinfo_short
@ cdecl -arch=win64 ??0?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z money_put_ctor_locinfo_short
@ thiscall -arch=i386 ??0?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@I@Z money_put_ctor_refs_short
@ cdecl -arch=win64 ??0?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAA@_K@Z money_put_ctor_refs_short
@ thiscall -arch=i386 ??0?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z money_put_ctor_locinfo_wchar
@ cdecl -arch=win64 ??0?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z money_put_ctor_locinfo_wchar
@ thiscall -arch=i386 ??0?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QAE@I@Z money_put_ctor_refs_wchar
@ cdecl -arch=win64 ??0?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEAA@_K@Z money_put_ctor_refs_wchar
@ thiscall -arch=i386 ??0?$moneypunct@D$00@std@@IAE@PBDI@Z moneypunct_intl_ctor_name_char
@ cdecl -arch=win64 ??0?$moneypunct@D$00@std@@IEAA@PEBD_K@Z moneypunct_intl_ctor_name_char
@ thiscall -arch=i386 ??0?$moneypunct@D$00@std@@QAE@ABV_Locinfo@1@I@Z moneypunct_intl_ctor_locinfo_old_char
@ cdecl -arch=win64 ??0?$moneypunct@D$00@std@@QEAA@AEBV_Locinfo@1@_K@Z moneypunct_intl_ctor_locinfo_old_char
@ thiscall -arch=i386 ??0?$moneypunct@D$00@std@@QAE@I@Z moneypunct_intl_ctor_refs_char
@ cdecl -arch=win64 ??0?$moneypunct@D$00@std@@QEAA@_K@Z moneypunct_intl_ctor_refs_char
@ thiscall -arch=i386 ??0?$moneypunct@D$0A@@std@@IAE@PBDI@Z moneypunct_ctor_name_char
@ cdecl -arch=win64 ??0?$moneypunct@D$0A@@std@@IEAA@PEBD_K@Z moneypunct_ctor_name_char
@ thiscall -arch=i386 ??0?$moneypunct@D$0A@@std@@QAE@ABV_Locinfo@1@I@Z moneypunct_ctor_locinfo_old_char
@ cdecl -arch=win64 ??0?$moneypunct@D$0A@@std@@QEAA@AEBV_Locinfo@1@_K@Z moneypunct_ctor_locinfo_old_char
@ thiscall -arch=i386 ??0?$moneypunct@D$0A@@std@@QAE@I@Z moneypunct_ctor_refs_char
@ cdecl -arch=win64 ??0?$moneypunct@D$0A@@std@@QEAA@_K@Z moneypunct_ctor_refs_char
@ thiscall -arch=i386 ??0?$moneypunct@G$00@std@@IAE@PBDI@Z moneypunct_intl_ctor_name_short
@ cdecl -arch=win64 ??0?$moneypunct@G$00@std@@IEAA@PEBD_K@Z moneypunct_intl_ctor_name_short
@ thiscall -arch=i386 ??0?$moneypunct@G$00@std@@QAE@ABV_Locinfo@1@I@Z moneypunct_intl_ctor_locinfo_old_short
@ cdecl -arch=win64 ??0?$moneypunct@G$00@std@@QEAA@AEBV_Locinfo@1@_K@Z moneypunct_intl_ctor_locinfo_old_short
@ thiscall -arch=i386 ??0?$moneypunct@G$00@std@@QAE@I@Z moneypunct_intl_ctor_refs_short
@ cdecl -arch=win64 ??0?$moneypunct@G$00@std@@QEAA@_K@Z moneypunct_intl_ctor_refs_short
@ thiscall -arch=i386 ??0?$moneypunct@G$0A@@std@@IAE@PBDI@Z moneypunct_ctor_name_short
@ cdecl -arch=win64 ??0?$moneypunct@G$0A@@std@@IEAA@PEBD_K@Z moneypunct_ctor_name_short
@ thiscall -arch=i386 ??0?$moneypunct@G$0A@@std@@QAE@ABV_Locinfo@1@I@Z moneypunct_ctor_locinfo_old_short
@ cdecl -arch=win64 ??0?$moneypunct@G$0A@@std@@QEAA@AEBV_Locinfo@1@_K@Z moneypunct_ctor_locinfo_old_short
@ thiscall -arch=i386 ??0?$moneypunct@G$0A@@std@@QAE@I@Z moneypunct_ctor_refs_short
@ cdecl -arch=win64 ??0?$moneypunct@G$0A@@std@@QEAA@_K@Z moneypunct_ctor_refs_short
@ thiscall -arch=i386 ??0?$moneypunct@_W$00@std@@IAE@PBDI@Z moneypunct_intl_ctor_name_wchar
@ cdecl -arch=win64 ??0?$moneypunct@_W$00@std@@IEAA@PEBD_K@Z moneypunct_intl_ctor_name_wchar
@ thiscall -arch=i386 ??0?$moneypunct@_W$00@std@@QAE@ABV_Locinfo@1@I@Z moneypunct_intl_ctor_locinfo_old_wchar
@ cdecl -arch=win64 ??0?$moneypunct@_W$00@std@@QEAA@AEBV_Locinfo@1@_K@Z moneypunct_intl_ctor_locinfo_old_wchar
@ thiscall -arch=i386 ??0?$moneypunct@_W$00@std@@QAE@I@Z moneypunct_intl_ctor_refs_wchar
@ cdecl -arch=win64 ??0?$moneypunct@_W$00@std@@QEAA@_K@Z moneypunct_intl_ctor_refs_wchar
@ thiscall -arch=i386 ??0?$moneypunct@_W$0A@@std@@IAE@PBDI@Z moneypunct_ctor_name_wchar
@ cdecl -arch=win64 ??0?$moneypunct@_W$0A@@std@@IEAA@PEBD_K@Z moneypunct_ctor_name_wchar
@ thiscall -arch=i386 ??0?$moneypunct@_W$0A@@std@@QAE@ABV_Locinfo@1@I@Z moneypunct_ctor_locinfo_old_wchar
@ cdecl -arch=win64 ??0?$moneypunct@_W$0A@@std@@QEAA@AEBV_Locinfo@1@_K@Z moneypunct_ctor_locinfo_old_wchar
@ thiscall -arch=i386 ??0?$moneypunct@_W$0A@@std@@QAE@I@Z moneypunct_ctor_refs_wchar
@ cdecl -arch=win64 ??0?$moneypunct@_W$0A@@std@@QEAA@_K@Z moneypunct_ctor_refs_wchar
@ thiscall -arch=i386 ??0?$numpunct@D@std@@IAE@PBDI@Z numpunct_char_ctor_name_old
@ cdecl -arch=win64 ??0?$numpunct@D@std@@IEAA@PEBD_K@Z numpunct_char_ctor_name_old
@ thiscall -arch=i386 ??0?$numpunct@D@std@@QAE@ABV_Locinfo@1@I@Z numpunct_char_ctor_locinfo_old
@ cdecl -arch=win64 ??0?$numpunct@D@std@@QEAA@AEBV_Locinfo@1@_K@Z numpunct_char_ctor_locinfo_old
@ thiscall -arch=i386 ??0?$numpunct@G@std@@IAE@PBDI@Z numpunct_short_ctor_name_old
@ cdecl -arch=win64 ??0?$numpunct@G@std@@IEAA@PEBD_K@Z numpunct_short_ctor_name_old
@ thiscall -arch=i386 ??0?$numpunct@G@std@@QAE@ABV_Locinfo@1@I@Z numpunct_short_ctor_locinfo_old
@ cdecl -arch=win64 ??0?$numpunct@G@std@@QEAA@AEBV_Locinfo@1@_K@Z numpunct_short_ctor_locinfo_old
@ thiscall -arch=i386 ??0?$numpunct@_W@std@@IAE@PBDI@Z numpunct_wchar_ctor_name_old
@ cdecl -arch=win64 ??0?$numpunct@_W@std@@IEAA@PEBD_K@Z numpunct_wchar_ctor_name_old
@ thiscall -arch=i386 ??0?$numpunct@_W@std@@QAE@ABV_Locinfo@1@I@Z numpunct_wchar_ctor_locinfo_old
@ cdecl -arch=win64 ??0?$numpunct@_W@std@@QEAA@AEBV_Locinfo@1@_K@Z numpunct_wchar_ctor_locinfo_old
@ thiscall -arch=i386 ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IAE@PBDI@Z time_get_short_ctor_name
@ cdecl -arch=win64 ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IEAA@PEBD_K@Z time_get_short_ctor_name
@ thiscall -arch=i386 ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z time_get_short_ctor_locinfo
@ cdecl -arch=win64 ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAA@AEBV_Locinfo@1@_K@Z time_get_short_ctor_locinfo
@ thiscall -arch=i386 ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@I@Z time_get_short_ctor_refs
@ cdecl -arch=win64 ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAA@_K@Z time_get_short_ctor_refs
@ thiscall -arch=i386 ??0_UShinit@std@@QAE@XZ _UShinit_ctor
@ cdecl -arch=win64 ??0_UShinit@std@@QEAA@XZ _UShinit_ctor
@ thiscall -arch=i386 ??0messages_base@std@@QAE@I@Z messages_base_ctor_refs
@ cdecl -arch=win64 ??0messages_base@std@@QEAA@_K@Z messages_base_ctor_refs
@ thiscall -arch=i386 ??0money_base@std@@QAE@I@Z money_base_ctor_refs
@ cdecl -arch=win64 ??0money_base@std@@QEAA@_K@Z money_base_ctor_refs
@ thiscall -arch=i386 ??0time_base@std@@QAE@I@Z time_base_ctor_refs
@ cdecl -arch=win64 ??0time_base@std@@QEAA@_K@Z time_base_ctor_refs
@ thiscall -arch=i386 ??1?$_Mpunct@D@std@@MAE@XZ mpunct_dtor_char
@ cdecl -arch=win64 ??1?$_Mpunct@D@std@@MEAA@XZ mpunct_dtor_char
@ thiscall -arch=i386 ??1?$_Mpunct@G@std@@MAE@XZ mpunct_dtor_short
@ cdecl -arch=win64 ??1?$_Mpunct@G@std@@MEAA@XZ mpunct_dtor_short
@ thiscall -arch=i386 ??1?$_Mpunct@_W@std@@MAE@XZ mpunct_dtor_wchar
@ cdecl -arch=win64 ??1?$_Mpunct@_W@std@@MEAA@XZ mpunct_dtor_wchar
@ thiscall -arch=i386 ??1?$messages@D@std@@MAE@XZ messages_dtor_char
@ cdecl -arch=win64 ??1?$messages@D@std@@MEAA@XZ messages_dtor_char
@ thiscall -arch=i386 ??1?$messages@G@std@@MAE@XZ messages_dtor_short
@ cdecl -arch=win64 ??1?$messages@G@std@@MEAA@XZ messages_dtor_short
@ thiscall -arch=i386 ??1?$messages@_W@std@@MAE@XZ messages_dtor_wchar
@ cdecl -arch=win64 ??1?$messages@_W@std@@MEAA@XZ messages_dtor_wchar
@ thiscall -arch=i386 ??1?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MAE@XZ money_get_dtor_char
@ cdecl -arch=win64 ??1?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEAA@XZ money_get_dtor_char
@ thiscall -arch=i386 ??1?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MAE@XZ money_get_dtor_short
@ cdecl -arch=win64 ??1?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEAA@XZ money_get_dtor_short
@ thiscall -arch=i386 ??1?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MAE@XZ money_get_dtor_wchar
@ cdecl -arch=win64 ??1?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MEAA@XZ money_get_dtor_wchar
@ thiscall -arch=i386 ??1?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MAE@XZ money_put_dtor_char
@ cdecl -arch=win64 ??1?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEAA@XZ money_put_dtor_char
@ thiscall -arch=i386 ??1?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MAE@XZ money_put_dtor_short
@ cdecl -arch=win64 ??1?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEAA@XZ money_put_dtor_short
@ thiscall -arch=i386 ??1?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MAE@XZ money_put_dtor_wchar
@ cdecl -arch=win64 ??1?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MEAA@XZ money_put_dtor_wchar
@ thiscall -arch=i386 ??1?$moneypunct@D$00@std@@MAE@XZ mpunct_dtor_char
@ cdecl -arch=win64 ??1?$moneypunct@D$00@std@@MEAA@XZ mpunct_dtor_char
@ thiscall -arch=i386 ??1?$moneypunct@D$0A@@std@@MAE@XZ mpunct_dtor_char
@ cdecl -arch=win64 ??1?$moneypunct@D$0A@@std@@MEAA@XZ mpunct_dtor_char
@ thiscall -arch=i386 ??1?$moneypunct@G$00@std@@MAE@XZ mpunct_dtor_short
@ cdecl -arch=win64 ??1?$moneypunct@G$00@std@@MEAA@XZ mpunct_dtor_short
@ thiscall -arch=i386 ??1?$moneypunct@G$0A@@std@@MAE@XZ mpunct_dtor_short
@ cdecl -arch=win64 ??1?$moneypunct@G$0A@@std@@MEAA@XZ mpunct_dtor_short
@ thiscall -arch=i386 ??1?$moneypunct@_W$00@std@@MAE@XZ mpunct_dtor_wchar
@ cdecl -arch=win64 ??1?$moneypunct@_W$00@std@@MEAA@XZ mpunct_dtor_wchar
@ thiscall -arch=i386 ??1?$moneypunct@_W$0A@@std@@MAE@XZ mpunct_dtor_wchar
@ cdecl -arch=win64 ??1?$moneypunct@_W$0A@@std@@MEAA@XZ mpunct_dtor_wchar
@ thiscall -arch=i386 ??1?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MAE@XZ time_get_wchar_dtor
@ cdecl -arch=win64 ??1?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEAA@XZ time_get_wchar_dtor
@ thiscall -arch=i386 ??1_UShinit@std@@QAE@XZ _UShinit_dtor
@ cdecl -arch=win64 ??1_UShinit@std@@QEAA@XZ _UShinit_dtor
@ thiscall -arch=i386 ??1messages_base@std@@UAE@XZ messages_base_dtor
@ cdecl -arch=win64 ??1messages_base@std@@UEAA@XZ messages_base_dtor
@ thiscall -arch=i386 ??1money_base@std@@UAE@XZ money_base_dtor
@ cdecl -arch=win64 ??1money_base@std@@UEAA@XZ money_base_dtor
@ thiscall -arch=i386 ??1time_base@std@@UAE@XZ time_base_dtor
@ cdecl -arch=win64 ??1time_base@std@@UEAA@XZ time_base_dtor
@ thiscall -arch=i386 ??4?$_Allocator_base@D@std@@QAEAAU01@ABU01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$_Allocator_base@D@std@@QEAAAEAU01@AEBU01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$_Allocator_base@G@std@@QAEAAU01@ABU01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$_Allocator_base@G@std@@QEAAAEAU01@AEBU01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$_Allocator_base@_W@std@@QAEAAU01@ABU01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$_Allocator_base@_W@std@@QEAAAEAU01@AEBU01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$_Iosb@H@std@@QAEAAV01@ABV01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$_Iosb@H@std@@QEAAAEAV01@AEBV01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$_Locbase@H@std@@QAEAAV01@ABV01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$_Locbase@H@std@@QEAAAEAV01@AEBV01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$char_traits@D@std@@QAEAAU01@ABU01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$char_traits@D@std@@QEAAAEAU01@AEBU01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$char_traits@G@std@@QAEAAU01@ABU01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$char_traits@G@std@@QEAAAEAU01@AEBU01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4?$char_traits@_W@std@@QAEAAU01@ABU01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4?$char_traits@_W@std@@QEAAAEAU01@AEBU01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4_Init_locks@std@@QAEAAV01@ABV01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4_Init_locks@std@@QEAAAEAV01@AEBV01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4_String_base@std@@QAEAAV01@ABV01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4_String_base@std@@QEAAAEAV01@AEBV01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??4_UShinit@std@@QAEAAV01@ABV01@@Z tcos_empty_class_assign
@ cdecl -arch=win64 ??4_UShinit@std@@QEAAAEAV01@AEBV01@@Z tcos_empty_class_assign
@ thiscall -arch=i386 ??5?$basic_istream@GU?$char_traits@G@std@@@std@@QAEAAV01@AAG@Z basic_istream_wchar_read_ushort
@ cdecl -arch=win64 ??5?$basic_istream@GU?$char_traits@G@std@@@std@@QEAAAEAV01@AEAG@Z basic_istream_wchar_read_ushort
@ extern ??_7?$_Mpunct@D@std@@6B@ mpunct_char_vtable
@ extern ??_7?$_Mpunct@G@std@@6B@ mpunct_short_vtable
@ extern ??_7?$_Mpunct@_W@std@@6B@ mpunct_wchar_vtable
@ extern ??_7?$messages@D@std@@6B@ messages_char_vtable
@ extern ??_7?$messages@G@std@@6B@ messages_short_vtable
@ extern ??_7?$messages@_W@std@@6B@ messages_wchar_vtable
@ extern ??_7?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@6B@ money_get_char_vtable
@ extern ??_7?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@6B@ money_get_short_vtable
@ extern ??_7?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@6B@ money_get_wchar_vtable
@ extern ??_7?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@6B@ money_put_char_vtable
@ extern ??_7?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@6B@ money_put_short_vtable
@ extern ??_7?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@6B@ money_put_wchar_vtable
@ extern ??_7?$moneypunct@D$00@std@@6B@ moneypunct_intl_char_vtable
@ extern ??_7?$moneypunct@D$0A@@std@@6B@ moneypunct_char_vtable
@ extern ??_7?$moneypunct@G$00@std@@6B@ moneypunct_intl_short_vtable
@ extern ??_7?$moneypunct@G$0A@@std@@6B@ moneypunct_short_vtable
@ extern ??_7?$moneypunct@_W$00@std@@6B@ moneypunct_intl_wchar_vtable
@ extern ??_7?$moneypunct@_W$0A@@std@@6B@ moneypunct_wchar_vtable
@ extern ??_7?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@6B@ time_get_short_vtable
@ extern ??_7messages_base@std@@6B@ messages_base_vtable
@ extern ??_7money_base@std@@6B@ money_base_vtable
@ extern ??_7time_base@std@@6B@ time_base_vtable
@ thiscall -arch=i386 ??_F?$messages@D@std@@QAEXXZ messages_ctor_char
@ cdecl -arch=win64 ??_F?$messages@D@std@@QEAAXXZ messages_ctor_char
@ thiscall -arch=i386 ??_F?$messages@G@std@@QAEXXZ messages_ctor_short
@ cdecl -arch=win64 ??_F?$messages@G@std@@QEAAXXZ messages_ctor_short
@ thiscall -arch=i386 ??_F?$messages@_W@std@@QAEXXZ messages_ctor_wchar
@ cdecl -arch=win64 ??_F?$messages@_W@std@@QEAAXXZ messages_ctor_wchar
@ thiscall -arch=i386 ??_F?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAEXXZ money_get_ctor_char
@ cdecl -arch=win64 ??_F?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAAXXZ money_get_ctor_char
@ thiscall -arch=i386 ??_F?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAEXXZ money_get_ctor_short
@ cdecl -arch=win64 ??_F?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAAXXZ money_get_ctor_short
@ thiscall -arch=i386 ??_F?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QAEXXZ money_get_ctor_wchar
@ cdecl -arch=win64 ??_F?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEAAXXZ money_get_ctor_wchar
@ thiscall -arch=i386 ??_F?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAEXXZ money_put_ctor_char
@ cdecl -arch=win64 ??_F?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAAXXZ money_put_ctor_char
@ thiscall -arch=i386 ??_F?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAEXXZ money_put_ctor_short
@ cdecl -arch=win64 ??_F?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAAXXZ money_put_ctor_short
@ thiscall -arch=i386 ??_F?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QAEXXZ money_put_ctor_wchar
@ cdecl -arch=win64 ??_F?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEAAXXZ money_put_ctor_wchar
@ thiscall -arch=i386 ??_F?$moneypunct@D$00@std@@QAEXXZ moneypunct_intl_ctor_char
@ cdecl -arch=win64 ??_F?$moneypunct@D$00@std@@QEAAXXZ moneypunct_intl_ctor_char
@ thiscall -arch=i386 ??_F?$moneypunct@D$0A@@std@@QAEXXZ moneypunct_ctor_char
@ cdecl -arch=win64 ??_F?$moneypunct@D$0A@@std@@QEAAXXZ moneypunct_ctor_char
@ thiscall -arch=i386 ??_F?$moneypunct@G$00@std@@QAEXXZ moneypunct_intl_ctor_short
@ cdecl -arch=win64 ??_F?$moneypunct@G$00@std@@QEAAXXZ moneypunct_intl_ctor_short
@ thiscall -arch=i386 ??_F?$moneypunct@G$0A@@std@@QAEXXZ moneypunct_ctor_short
@ cdecl -arch=win64 ??_F?$moneypunct@G$0A@@std@@QEAAXXZ moneypunct_ctor_short
@ thiscall -arch=i386 ??_F?$moneypunct@_W$00@std@@QAEXXZ moneypunct_intl_ctor_wchar
@ cdecl -arch=win64 ??_F?$moneypunct@_W$00@std@@QEAAXXZ moneypunct_intl_ctor_wchar
@ thiscall -arch=i386 ??_F?$moneypunct@_W$0A@@std@@QAEXXZ moneypunct_ctor_wchar
@ cdecl -arch=win64 ??_F?$moneypunct@_W$0A@@std@@QEAAXXZ moneypunct_ctor_wchar
@ thiscall -arch=i386 ??_F?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAEXXZ time_get_short_ctor
@ cdecl -arch=win64 ??_F?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEAAXXZ time_get_short_ctor
@ thiscall -arch=i386 ??_Fmessages_base@std@@QAEXXZ messages_base_ctor
@ cdecl -arch=win64 ??_Fmessages_base@std@@QEAAXXZ messages_base_ctor
@ thiscall -arch=i386 ??_Fmoney_base@std@@QAEXXZ money_base_ctor
@ cdecl -arch=win64 ??_Fmoney_base@std@@QEAAXXZ money_base_ctor
@ thiscall -arch=i386 ??_Ftime_base@std@@QAEXXZ time_base_ctor
@ cdecl -arch=win64 ??_Ftime_base@std@@QEAAXXZ time_base_ctor
@ cdecl ?_Atexit@@YAXP6AXXZ@Z _Atexit
@ extern -arch=win64 ?_Cl@?5???$log@M@std@@YA?AV?$complex@M@1@AEBV21@@Z@4MB tcos_complex_log_Cl_float
@ extern -arch=win32 ?_Cl@?5???$log@N@std@@YA?AV?$complex@N@1@ABV21@@Z@4NB tcos_complex_log_Cl_double
@ extern -arch=win64 ?_Cl@?5???$log@N@std@@YA?AV?$complex@N@1@AEBV21@@Z@4NB tcos_complex_log_Cl_double
@ extern -arch=win64 ?_Cm@?5???$log@M@std@@YA?AV?$complex@M@1@AEBV21@@Z@4MB tcos_complex_log_Cm_float
@ extern -arch=win64 ?_Cm@?5???$log@N@std@@YA?AV?$complex@N@1@AEBV21@@Z@4NB tcos_complex_log_Cm_double
@ cdecl -arch=win32 ?_Debug_message@std@@YAXPBD0@Z std__Debug_message
@ cdecl -arch=win64 ?_Debug_message@std@@YAXPEBD0@Z std__Debug_message
@ cdecl -arch=win32 ?_Exp@?$_Ctraits@M@std@@SAFPAMMF@Z _Ctraits_float__Exp
@ cdecl -arch=win64 ?_Exp@?$_Ctraits@M@std@@SAFPEAMMF@Z _Ctraits_float__Exp
@ cdecl -arch=win32 ?_Exp@?$_Ctraits@N@std@@SAFPANNF@Z _Ctraits_double__Exp
@ cdecl -arch=win64 ?_Exp@?$_Ctraits@N@std@@SAFPEANNF@Z _Ctraits_double__Exp
@ cdecl -arch=win32 ?_Exp@?$_Ctraits@O@std@@SAFPAOOF@Z _Ctraits_double__Exp
@ cdecl -arch=win64 ?_Exp@?$_Ctraits@O@std@@SAFPEAOOF@Z _Ctraits_double__Exp
@ cdecl -arch=win32 ?_Getcat@?$messages@D@std@@SAIPAPBVfacet@locale@2@@Z messages__Getcat_old_char
@ cdecl -arch=win64 ?_Getcat@?$messages@D@std@@SA_KPEAPEBVfacet@locale@2@@Z messages__Getcat_old_char
@ cdecl -arch=win32 ?_Getcat@?$messages@G@std@@SAIPAPBVfacet@locale@2@@Z messages__Getcat_old_short
@ cdecl -arch=win64 ?_Getcat@?$messages@G@std@@SA_KPEAPEBVfacet@locale@2@@Z messages__Getcat_old_short
@ cdecl -arch=win32 ?_Getcat@?$messages@_W@std@@SAIPAPBVfacet@locale@2@@Z messages__Getcat_old_wchar
@ cdecl -arch=win64 ?_Getcat@?$messages@_W@std@@SA_KPEAPEBVfacet@locale@2@@Z messages__Getcat_old_wchar
@ cdecl -arch=win32 ?_Getcat@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z money_get__Getcat_old_char
@ cdecl -arch=win64 ?_Getcat@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z money_get__Getcat_old_char
@ cdecl -arch=win32 ?_Getcat@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z money_get__Getcat_old_short
@ cdecl -arch=win64 ?_Getcat@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z money_get__Getcat_old_short
@ cdecl -arch=win32 ?_Getcat@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z money_get__Getcat_old_wchar
@ cdecl -arch=win64 ?_Getcat@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z money_get__Getcat_old_wchar
@ cdecl -arch=win32 ?_Getcat@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z money_put__Getcat_old_char
@ cdecl -arch=win64 ?_Getcat@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z money_put__Getcat_old_char
@ cdecl -arch=win32 ?_Getcat@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z money_put__Getcat_old_short
@ cdecl -arch=win64 ?_Getcat@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z money_put__Getcat_old_short
@ cdecl -arch=win32 ?_Getcat@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z money_put__Getcat_old_wchar
@ cdecl -arch=win64 ?_Getcat@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z money_put__Getcat_old_wchar
@ cdecl -arch=win32 ?_Getcat@?$moneypunct@D$00@std@@SAIPAPBVfacet@locale@2@@Z moneypunct_intl__Getcat_old_char
@ cdecl -arch=win64 ?_Getcat@?$moneypunct@D$00@std@@SA_KPEAPEBVfacet@locale@2@@Z moneypunct_intl__Getcat_old_char
@ cdecl -arch=win32 ?_Getcat@?$moneypunct@D$0A@@std@@SAIPAPBVfacet@locale@2@@Z moneypunct__Getcat_old_char
@ cdecl -arch=win64 ?_Getcat@?$moneypunct@D$0A@@std@@SA_KPEAPEBVfacet@locale@2@@Z moneypunct__Getcat_old_char
@ cdecl -arch=win32 ?_Getcat@?$moneypunct@G$00@std@@SAIPAPBVfacet@locale@2@@Z moneypunct_intl__Getcat_old_short
@ cdecl -arch=win64 ?_Getcat@?$moneypunct@G$00@std@@SA_KPEAPEBVfacet@locale@2@@Z moneypunct_intl__Getcat_old_short
@ cdecl -arch=win32 ?_Getcat@?$moneypunct@G$0A@@std@@SAIPAPBVfacet@locale@2@@Z moneypunct__Getcat_old_short
@ cdecl -arch=win64 ?_Getcat@?$moneypunct@G$0A@@std@@SA_KPEAPEBVfacet@locale@2@@Z moneypunct__Getcat_old_short
@ cdecl -arch=win32 ?_Getcat@?$moneypunct@_W$00@std@@SAIPAPBVfacet@locale@2@@Z moneypunct_intl__Getcat_old_wchar
@ cdecl -arch=win64 ?_Getcat@?$moneypunct@_W$00@std@@SA_KPEAPEBVfacet@locale@2@@Z moneypunct_intl__Getcat_old_wchar
@ cdecl -arch=win32 ?_Getcat@?$moneypunct@_W$0A@@std@@SAIPAPBVfacet@locale@2@@Z moneypunct__Getcat_old_wchar
@ cdecl -arch=win64 ?_Getcat@?$moneypunct@_W$0A@@std@@SA_KPEAPEBVfacet@locale@2@@Z moneypunct__Getcat_old_wchar
@ cdecl -arch=win32 ?_Getcat@?$time_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z time_get_char__Getcat_old
@ cdecl -arch=win64 ?_Getcat@?$time_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z time_get_char__Getcat_old
@ cdecl -arch=win32 ?_Getcat@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z time_get_short__Getcat_old
@ cdecl -arch=win64 ?_Getcat@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z time_get_short__Getcat_old
@ cdecl -arch=win32 ?_Getcat@?$time_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z time_get_wchar__Getcat_old
@ cdecl -arch=win64 ?_Getcat@?$time_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@SA_KPEAPEBVfacet@locale@2@@Z time_get_wchar__Getcat_old
@ thiscall -arch=win32 ?_Getint@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@ABAHAAV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@0HHAAH@Z time_get_wchar__Getint
@ cdecl -arch=win64 ?_Getint@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@AEBAHAEAV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@0HHAEAH@Z time_get_wchar__Getint
@ thiscall -arch=i386 ?_Getmfld@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@ABE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AAV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@0_NAAVios_base@2@@Z money_get__Getmfld_char
@ cdecl -arch=win64 ?_Getmfld@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@AEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEAV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@0_NAEAVios_base@2@@Z money_get__Getmfld_char
@ thiscall -arch=i386 ?_Getmfld@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@ABE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@AAV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@0_NAAVios_base@2@@Z money_get__Getmfld_short
@ cdecl -arch=win64 ?_Getmfld@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@AEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@AEAV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@0_NAEAVios_base@2@@Z money_get__Getmfld_short
@ thiscall -arch=i386 ?_Getmfld@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@ABE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@AAV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@0_NAAVios_base@2@@Z money_get__Getmfld_wchar
@ cdecl -arch=win64 ?_Getmfld@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@AEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@AEAV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@0_NAEAVios_base@2@@Z money_get__Getmfld_wchar
@ cdecl ?_Infv@?$_Ctraits@M@std@@SAMM@Z _Ctraits_float__Infv
@ cdecl ?_Infv@?$_Ctraits@N@std@@SANN@Z _Ctraits_double__Infv
@ cdecl ?_Infv@?$_Ctraits@O@std@@SAOO@Z _Ctraits_double__Infv
@ thiscall -arch=i386 ?_Init@?$_Mpunct@D@std@@IAEXABV_Locinfo@2@@Z mpunct__Init_old_char
@ cdecl -arch=win64 ?_Init@?$_Mpunct@D@std@@IEAAXAEBV_Locinfo@2@@Z mpunct__Init_old_char
@ thiscall -arch=i386 ?_Init@?$_Mpunct@G@std@@IAEXABV_Locinfo@2@@Z mpunct__Init_old_short
@ cdecl -arch=win64 ?_Init@?$_Mpunct@G@std@@IEAAXAEBV_Locinfo@2@@Z mpunct__Init_old_short
@ thiscall -arch=i386 ?_Init@?$_Mpunct@_W@std@@IAEXABV_Locinfo@2@@Z mpunct__Init_old_wchar
@ cdecl -arch=win64 ?_Init@?$_Mpunct@_W@std@@IEAAXAEBV_Locinfo@2@@Z mpunct__Init_old_wchar
@ thiscall -arch=i386 ?_Init@?$messages@D@std@@IAEXABV_Locinfo@2@@Z messages__Init_char
@ cdecl -arch=win64 ?_Init@?$messages@D@std@@IEAAXAEBV_Locinfo@2@@Z messages__Init_char
@ thiscall -arch=i386 ?_Init@?$messages@G@std@@IAEXABV_Locinfo@2@@Z messages__Init_short
@ cdecl -arch=win64 ?_Init@?$messages@G@std@@IEAAXAEBV_Locinfo@2@@Z messages__Init_short
@ thiscall -arch=i386 ?_Init@?$messages@_W@std@@IAEXABV_Locinfo@2@@Z messages__Init_wchar
@ cdecl -arch=win64 ?_Init@?$messages@_W@std@@IEAAXAEBV_Locinfo@2@@Z messages__Init_wchar
@ thiscall -arch=i386 ?_Init@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z money_get__Init_char
@ cdecl -arch=win64 ?_Init@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z money_get__Init_char
@ thiscall -arch=i386 ?_Init@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z money_get__Init_short
@ cdecl -arch=win64 ?_Init@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z money_get__Init_short
@ thiscall -arch=i386 ?_Init@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z money_get__Init_wchar
@ cdecl -arch=win64 ?_Init@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z money_get__Init_wchar
@ thiscall -arch=i386 ?_Init@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z money_put__Init_char
@ cdecl -arch=win64 ?_Init@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z money_put__Init_char
@ thiscall -arch=i386 ?_Init@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z money_put__Init_short
@ cdecl -arch=win64 ?_Init@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z money_put__Init_short
@ thiscall -arch=i386 ?_Init@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z money_put__Init_wchar
@ cdecl -arch=win64 ?_Init@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z money_put__Init_wchar
@ thiscall -arch=i386 ?_Init@?$numpunct@D@std@@IAEXABV_Locinfo@2@@Z numpunct_char__Init_old
@ cdecl -arch=win64 ?_Init@?$numpunct@D@std@@IEAAXAEBV_Locinfo@2@@Z numpunct_char__Init_old
@ thiscall -arch=i386 ?_Init@?$numpunct@G@std@@IAEXABV_Locinfo@2@@Z numpunct_short__Init_old
@ cdecl -arch=win64 ?_Init@?$numpunct@G@std@@IEAAXAEBV_Locinfo@2@@Z numpunct_short__Init_old
@ thiscall -arch=i386 ?_Init@?$numpunct@_W@std@@IAEXABV_Locinfo@2@@Z numpunct_wchar__Init_old
@ cdecl -arch=win64 ?_Init@?$numpunct@_W@std@@IEAAXAEBV_Locinfo@2@@Z numpunct_wchar__Init_old
@ thiscall -arch=i386 ?_Init@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z time_get_wchar__Init
@ cdecl -arch=win64 ?_Init@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IEAAXAEBV_Locinfo@2@@Z time_get_wchar__Init
@ extern ?_Init_cnt@_UShinit@std@@0HA _UShinit__Init_cnt
@ thiscall -arch=i386 ?_Makpat@?$_Mpunct@D@std@@AAEXAAUpattern@money_base@2@III@Z mpunct__Makpat_char
@ cdecl -arch=win64 ?_Makpat@?$_Mpunct@D@std@@AEAAXAEAUpattern@money_base@2@III@Z mpunct__Makpat_char
@ thiscall -arch=i386 ?_Makpat@?$_Mpunct@G@std@@AAEXAAUpattern@money_base@2@III@Z mpunct__Makpat_short
@ cdecl -arch=win64 ?_Makpat@?$_Mpunct@G@std@@AEAAXAEAUpattern@money_base@2@III@Z mpunct__Makpat_short
@ thiscall -arch=i386 ?_Makpat@?$_Mpunct@_W@std@@AAEXAAUpattern@money_base@2@III@Z mpunct__Makpat_wchar
@ cdecl -arch=win64 ?_Makpat@?$_Mpunct@_W@std@@AEAAXAEAUpattern@money_base@2@III@Z mpunct__Makpat_wchar
@ cdecl ?_Nanv@?$_Ctraits@M@std@@SAMM@Z _Ctraits_float__Nanv
@ cdecl ?_Nanv@?$_Ctraits@N@std@@SANN@Z _Ctraits_double__Nanv
@ cdecl ?_Nanv@?$_Ctraits@O@std@@SAOO@Z _Ctraits_double__Nanv
@ extern -arch=win64 ?_Oneplusroot2high@?CA@???$_Fabs@M@std@@YAMAEBV?$complex@M@1@PEAH@Z@4MB tcos_complex_fabs_Oneplusroot2high_float
@ extern -arch=win64 ?_Oneplusroot2high@?CA@???$_Fabs@N@std@@YANAEBV?$complex@N@1@PEAH@Z@4NB tcos_complex_fabs_Oneplusroot2high_double
@ extern -arch=win64 ?_Oneplusroot2low@?CA@???$_Fabs@M@std@@YAMAEBV?$complex@M@1@PEAH@Z@4MB tcos_complex_fabs_Oneplusroot2low_float
@ extern -arch=win32 ?_Oneplusroot2low@?CA@???$_Fabs@N@std@@YANABV?$complex@N@1@PAH@Z@4NB tcos_complex_fabs_Oneplusroot2low_double
@ extern -arch=win64 ?_Oneplusroot2low@?CA@???$_Fabs@N@std@@YANAEBV?$complex@N@1@PEAH@Z@4NB tcos_complex_fabs_Oneplusroot2low_double
@ cdecl -arch=win32 ?_Put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@V?$_String_const_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@I@Z money_put__Put_char
@ cdecl -arch=win64 ?_Put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@V?$_String_const_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@_K@Z money_put__Put_char
@ cdecl -arch=win32 ?_Put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@V?$_String_const_iterator@GU?$char_traits@G@std@@V?$allocator@G@2@@2@I@Z money_put__Put_short
@ cdecl -arch=win64 ?_Put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@V?$_String_const_iterator@GU?$char_traits@G@std@@V?$allocator@G@2@@2@_K@Z money_put__Put_short
@ cdecl -arch=win32 ?_Put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@V?$_String_const_iterator@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@I@Z money_put__Put_wchar
@ cdecl -arch=win64 ?_Put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@V?$_String_const_iterator@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@_K@Z money_put__Put_wchar
@ thiscall -arch=i386 ?_Putmfld@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@ABE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@D1V?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_put__Putmfld_char
@ cdecl -arch=win64 ?_Putmfld@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@AEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAEAVios_base@2@D1V?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_put__Putmfld_char
@ thiscall -arch=i386 ?_Putmfld@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@ABE?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAAVios_base@2@G1V?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_put__Putmfld_short
@ cdecl -arch=win64 ?_Putmfld@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@AEBA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAEAVios_base@2@G1V?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_put__Putmfld_short
@ thiscall -arch=i386 ?_Putmfld@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@ABE?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAAVios_base@2@_W1V?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_put__Putmfld_wchar
@ cdecl -arch=win64 ?_Putmfld@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@AEBA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAEAVios_base@2@_W1V?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_put__Putmfld_wchar
@ cdecl -arch=win32 ?_Rep@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@DI@Z money_put__Rep_char
@ cdecl -arch=win64 ?_Rep@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@D_K@Z money_put__Rep_char
@ cdecl -arch=win32 ?_Rep@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@GI@Z money_put__Rep_short
@ cdecl -arch=win64 ?_Rep@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@G_K@Z money_put__Rep_short
@ cdecl -arch=win32 ?_Rep@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_WI@Z money_put__Rep_wchar
@ cdecl -arch=win64 ?_Rep@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_W_K@Z money_put__Rep_wchar
@ extern -arch=win64 ?_Root2@?CA@???$_Fabs@M@std@@YAMAEBV?$complex@M@1@PEAH@Z@4MB tcos_complex_fabs_Root2_float
@ extern -arch=win32 ?_Root2@?CA@???$_Fabs@N@std@@YANABV?$complex@N@1@PAH@Z@4NB tcos_complex_fabs_Root2_double
@ extern -arch=win64 ?_Root2@?CA@???$_Fabs@N@std@@YANAEBV?$complex@N@1@PEAH@Z@4NB tcos_complex_fabs_Root2_double
@ cdecl -arch=win32 ?_Throw@std@@YAXABVexception@stdext@@@Z std__Throw
@ cdecl -arch=win64 ?_Throw@std@@YAXAEBVexception@stdext@@@Z std__Throw
@ thiscall -arch=i386 ?_Tidy@?$_Mpunct@D@std@@AAEXXZ mpunct__Tidy_char
@ cdecl -arch=win64 ?_Tidy@?$_Mpunct@D@std@@AEAAXXZ mpunct__Tidy_char
@ thiscall -arch=i386 ?_Tidy@?$_Mpunct@G@std@@AAEXXZ mpunct__Tidy_short
@ cdecl -arch=win64 ?_Tidy@?$_Mpunct@G@std@@AEAAXXZ mpunct__Tidy_short
@ thiscall -arch=i386 ?_Tidy@?$_Mpunct@_W@std@@AAEXXZ mpunct__Tidy_wchar
@ cdecl -arch=win64 ?_Tidy@?$_Mpunct@_W@std@@AEAAXXZ mpunct__Tidy_wchar
@ thiscall -arch=i386 ?_Tidy@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@AAEXXZ time_get_wchar__Tidy
@ cdecl -arch=win64 ?_Tidy@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@AEAAXXZ time_get_wchar__Tidy
@ cdecl -arch=win32 ?_Xfsopen@std@@YAPAU_iobuf@@PB_W0H@Z std__Xfsopen
@ cdecl -arch=win64 ?_Xfsopen@std@@YAPEAU_iobuf@@PEB_W0H@Z std__Xfsopen
@ thiscall -arch=i386 ?close@?$messages@D@std@@QBEXH@Z messages_close_char
@ cdecl -arch=win64 ?close@?$messages@D@std@@QEBAXH@Z messages_close_char
@ thiscall -arch=i386 ?close@?$messages@G@std@@QBEXH@Z messages_close_short
@ cdecl -arch=win64 ?close@?$messages@G@std@@QEBAXH@Z messages_close_short
@ thiscall -arch=i386 ?close@?$messages@_W@std@@QBEXH@Z messages_close_wchar
@ cdecl -arch=win64 ?close@?$messages@_W@std@@QEBAXH@Z messages_close_wchar
@ thiscall -arch=i386 ?curr_symbol@?$_Mpunct@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_curr_symbol_char
@ cdecl -arch=win64 ?curr_symbol@?$_Mpunct@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_curr_symbol_char
@ thiscall -arch=i386 ?curr_symbol@?$_Mpunct@G@std@@QBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_curr_symbol_short
@ cdecl -arch=win64 ?curr_symbol@?$_Mpunct@G@std@@QEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_curr_symbol_short
@ thiscall -arch=i386 ?curr_symbol@?$_Mpunct@_W@std@@QBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_curr_symbol_wchar
@ cdecl -arch=win64 ?curr_symbol@?$_Mpunct@_W@std@@QEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_curr_symbol_wchar
@ thiscall -arch=i386 ?date_order@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AW4dateorder@time_base@2@XZ time_get_wchar_date_order
@ cdecl -arch=win64 ?date_order@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AW4dateorder@time_base@2@XZ time_get_wchar_date_order
@ thiscall -arch=i386 ?decimal_point@?$_Mpunct@D@std@@QBEDXZ mpunct_decimal_point_char
@ cdecl -arch=win64 ?decimal_point@?$_Mpunct@D@std@@QEBADXZ mpunct_decimal_point_char
@ thiscall -arch=i386 ?decimal_point@?$_Mpunct@G@std@@QBEGXZ mpunct_decimal_point_short
@ cdecl -arch=win64 ?decimal_point@?$_Mpunct@G@std@@QEBAGXZ mpunct_decimal_point_short
@ thiscall -arch=i386 ?decimal_point@?$_Mpunct@_W@std@@QBE_WXZ mpunct_decimal_point_wchar
@ cdecl -arch=win64 ?decimal_point@?$_Mpunct@_W@std@@QEBA_WXZ mpunct_decimal_point_wchar
@ thiscall -arch=i386 ?do_close@?$messages@D@std@@MBEXH@Z messages_do_close_char
@ cdecl -arch=win64 ?do_close@?$messages@D@std@@MEBAXH@Z messages_do_close_char
@ thiscall -arch=i386 ?do_close@?$messages@G@std@@MBEXH@Z messages_do_close_short
@ cdecl -arch=win64 ?do_close@?$messages@G@std@@MEBAXH@Z messages_do_close_short
@ thiscall -arch=i386 ?do_close@?$messages@_W@std@@MBEXH@Z messages_do_close_wchar
@ cdecl -arch=win64 ?do_close@?$messages@_W@std@@MEBAXH@Z messages_do_close_wchar
@ thiscall -arch=i386 ?do_curr_symbol@?$_Mpunct@D@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_curr_symbol_char
@ cdecl -arch=win64 ?do_curr_symbol@?$_Mpunct@D@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_curr_symbol_char
@ thiscall -arch=i386 ?do_curr_symbol@?$_Mpunct@G@std@@MBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_do_curr_symbol_short
@ cdecl -arch=win64 ?do_curr_symbol@?$_Mpunct@G@std@@MEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_do_curr_symbol_short
@ thiscall -arch=i386 ?do_curr_symbol@?$_Mpunct@_W@std@@MBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_do_curr_symbol_wchar
@ cdecl -arch=win64 ?do_curr_symbol@?$_Mpunct@_W@std@@MEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_do_curr_symbol_wchar
@ thiscall -arch=i386 ?do_date_order@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AW4dateorder@time_base@2@XZ time_get_wchar_do_date_order
@ cdecl -arch=win64 ?do_date_order@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AW4dateorder@time_base@2@XZ time_get_wchar_do_date_order
@ thiscall -arch=i386 ?do_decimal_point@?$_Mpunct@D@std@@MBEDXZ mpunct_do_decimal_point_char
@ cdecl -arch=win64 ?do_decimal_point@?$_Mpunct@D@std@@MEBADXZ mpunct_do_decimal_point_char
@ thiscall -arch=i386 ?do_decimal_point@?$_Mpunct@G@std@@MBEGXZ mpunct_do_decimal_point_short
@ cdecl -arch=win64 ?do_decimal_point@?$_Mpunct@G@std@@MEBAGXZ mpunct_do_decimal_point_short
@ thiscall -arch=i386 ?do_decimal_point@?$_Mpunct@_W@std@@MBE_WXZ mpunct_do_decimal_point_wchar
@ cdecl -arch=win64 ?do_decimal_point@?$_Mpunct@_W@std@@MEBA_WXZ mpunct_do_decimal_point_wchar
@ thiscall -arch=i386 ?do_frac_digits@?$_Mpunct@D@std@@MBEHXZ mpunct_do_frac_digits_char
@ cdecl -arch=win64 ?do_frac_digits@?$_Mpunct@D@std@@MEBAHXZ mpunct_do_frac_digits_char
@ thiscall -arch=i386 ?do_frac_digits@?$_Mpunct@G@std@@MBEHXZ mpunct_do_frac_digits_short
@ cdecl -arch=win64 ?do_frac_digits@?$_Mpunct@G@std@@MEBAHXZ mpunct_do_frac_digits_short
@ thiscall -arch=i386 ?do_frac_digits@?$_Mpunct@_W@std@@MBEHXZ mpunct_do_frac_digits_wchar
@ cdecl -arch=win64 ?do_frac_digits@?$_Mpunct@_W@std@@MEBAHXZ mpunct_do_frac_digits_wchar
@ thiscall -arch=i386 ?do_get@?$messages@D@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHABV32@@Z messages_do_get_char
@ cdecl -arch=win64 ?do_get@?$messages@D@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHAEBV32@@Z messages_do_get_char
@ thiscall -arch=i386 ?do_get@?$messages@G@std@@MBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@HHHABV32@@Z messages_do_get_short
@ cdecl -arch=win64 ?do_get@?$messages@G@std@@MEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@HHHAEBV32@@Z messages_do_get_short
@ thiscall -arch=i386 ?do_get@?$messages@_W@std@@MBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@HHHABV32@@Z messages_do_get_wchar
@ cdecl -arch=win64 ?do_get@?$messages@_W@std@@MEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@HHHAEBV32@@Z messages_do_get_wchar
@ thiscall -arch=i386 ?do_get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z money_get_do_get_ldouble_char
@ cdecl -arch=win64 ?do_get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAO@Z money_get_do_get_ldouble_char
@ thiscall -arch=i386 ?do_get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_get_do_get_str_char
@ cdecl -arch=win64 ?do_get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_get_do_get_str_char
@ thiscall -arch=i386 ?do_get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z money_get_do_get_ldouble_short
@ cdecl -arch=win64 ?do_get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAO@Z money_get_do_get_ldouble_short
@ thiscall -arch=i386 ?do_get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_get_do_get_str_short
@ cdecl -arch=win64 ?do_get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_get_do_get_str_short
@ thiscall -arch=i386 ?do_get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z money_get_do_get_ldouble_wchar
@ cdecl -arch=win64 ?do_get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAO@Z money_get_do_get_ldouble_wchar
@ thiscall -arch=i386 ?do_get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_get_do_get_str_wchar
@ cdecl -arch=win64 ?do_get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_get_do_get_str_wchar
@ thiscall -arch=i386 ?do_get_date@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_do_get_date
@ cdecl -arch=win64 ?do_get_date@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_do_get_date
@ thiscall -arch=i386 ?do_get_monthname@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_do_get_monthname
@ cdecl -arch=win64 ?do_get_monthname@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_do_get_monthname
@ thiscall -arch=i386 ?do_get_time@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_do_get_time
@ cdecl -arch=win64 ?do_get_time@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_do_get_time
@ thiscall -arch=i386 ?do_get_weekday@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_do_get_weekday
@ cdecl -arch=win64 ?do_get_weekday@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_do_get_weekday
@ thiscall -arch=i386 ?do_get_year@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_do_get_year
@ cdecl -arch=win64 ?do_get_year@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_do_get_year
@ thiscall -arch=i386 ?do_grouping@?$_Mpunct@D@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_grouping_char
@ cdecl -arch=win64 ?do_grouping@?$_Mpunct@D@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_grouping_char
@ thiscall -arch=i386 ?do_grouping@?$_Mpunct@G@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_grouping_short
@ cdecl -arch=win64 ?do_grouping@?$_Mpunct@G@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_grouping_short
@ thiscall -arch=i386 ?do_grouping@?$_Mpunct@_W@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_grouping_wchar
@ cdecl -arch=win64 ?do_grouping@?$_Mpunct@_W@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_grouping_wchar
@ thiscall -arch=i386 ?do_neg_format@?$_Mpunct@D@std@@MBE?AUpattern@money_base@2@XZ mpunct_do_neg_format_char
@ cdecl -arch=win64 ?do_neg_format@?$_Mpunct@D@std@@MEBA?AUpattern@money_base@2@XZ mpunct_do_neg_format_char
@ thiscall -arch=i386 ?do_neg_format@?$_Mpunct@G@std@@MBE?AUpattern@money_base@2@XZ mpunct_do_neg_format_short
@ cdecl -arch=win64 ?do_neg_format@?$_Mpunct@G@std@@MEBA?AUpattern@money_base@2@XZ mpunct_do_neg_format_short
@ thiscall -arch=i386 ?do_neg_format@?$_Mpunct@_W@std@@MBE?AUpattern@money_base@2@XZ mpunct_do_neg_format_wchar
@ cdecl -arch=win64 ?do_neg_format@?$_Mpunct@_W@std@@MEBA?AUpattern@money_base@2@XZ mpunct_do_neg_format_wchar
@ thiscall -arch=i386 ?do_negative_sign@?$_Mpunct@D@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_negative_sign_char
@ cdecl -arch=win64 ?do_negative_sign@?$_Mpunct@D@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_negative_sign_char
@ thiscall -arch=i386 ?do_negative_sign@?$_Mpunct@G@std@@MBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_do_negative_sign_short
@ cdecl -arch=win64 ?do_negative_sign@?$_Mpunct@G@std@@MEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_do_negative_sign_short
@ thiscall -arch=i386 ?do_negative_sign@?$_Mpunct@_W@std@@MBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_do_negative_sign_wchar
@ cdecl -arch=win64 ?do_negative_sign@?$_Mpunct@_W@std@@MEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_do_negative_sign_wchar
@ thiscall -arch=i386 ?do_open@?$messages@D@std@@MBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z messages_do_open_char
@ cdecl -arch=win64 ?do_open@?$messages@D@std@@MEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z messages_do_open_char
@ thiscall -arch=i386 ?do_open@?$messages@G@std@@MBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z messages_do_open_short
@ cdecl -arch=win64 ?do_open@?$messages@G@std@@MEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z messages_do_open_short
@ thiscall -arch=i386 ?do_open@?$messages@_W@std@@MBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z messages_do_open_wchar
@ cdecl -arch=win64 ?do_open@?$messages@_W@std@@MEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z messages_do_open_wchar
@ thiscall -arch=i386 ?do_pos_format@?$_Mpunct@D@std@@MBE?AUpattern@money_base@2@XZ mpunct_do_pos_format_char
@ cdecl -arch=win64 ?do_pos_format@?$_Mpunct@D@std@@MEBA?AUpattern@money_base@2@XZ mpunct_do_pos_format_char
@ thiscall -arch=i386 ?do_pos_format@?$_Mpunct@G@std@@MBE?AUpattern@money_base@2@XZ mpunct_do_pos_format_short
@ cdecl -arch=win64 ?do_pos_format@?$_Mpunct@G@std@@MEBA?AUpattern@money_base@2@XZ mpunct_do_pos_format_short
@ thiscall -arch=i386 ?do_pos_format@?$_Mpunct@_W@std@@MBE?AUpattern@money_base@2@XZ mpunct_do_pos_format_wchar
@ cdecl -arch=win64 ?do_pos_format@?$_Mpunct@_W@std@@MEBA?AUpattern@money_base@2@XZ mpunct_do_pos_format_wchar
@ thiscall -arch=i386 ?do_positive_sign@?$_Mpunct@D@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_positive_sign_char
@ cdecl -arch=win64 ?do_positive_sign@?$_Mpunct@D@std@@MEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_do_positive_sign_char
@ thiscall -arch=i386 ?do_positive_sign@?$_Mpunct@G@std@@MBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_do_positive_sign_short
@ cdecl -arch=win64 ?do_positive_sign@?$_Mpunct@G@std@@MEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_do_positive_sign_short
@ thiscall -arch=i386 ?do_positive_sign@?$_Mpunct@_W@std@@MBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_do_positive_sign_wchar
@ cdecl -arch=win64 ?do_positive_sign@?$_Mpunct@_W@std@@MEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_do_positive_sign_wchar
@ thiscall -arch=i386 ?do_put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_put_do_put_str_char
@ cdecl -arch=win64 ?do_put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAEAVios_base@2@DAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_put_do_put_str_char
@ thiscall -arch=i386 ?do_put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DO@Z money_put_do_put_ldouble_char
@ cdecl -arch=win64 ?do_put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAEAVios_base@2@DO@Z money_put_do_put_ldouble_char
@ thiscall -arch=i386 ?do_put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAAVios_base@2@GABV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_put_do_put_str_short
@ cdecl -arch=win64 ?do_put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAEAVios_base@2@GAEBV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_put_do_put_str_short
@ thiscall -arch=i386 ?do_put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAAVios_base@2@GO@Z money_put_do_put_ldouble_short
@ cdecl -arch=win64 ?do_put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@MEBA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAEAVios_base@2@GO@Z money_put_do_put_ldouble_short
@ thiscall -arch=i386 ?do_put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAAVios_base@2@_WABV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_put_do_put_str_wchar
@ cdecl -arch=win64 ?do_put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MEBA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAEAVios_base@2@_WAEBV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_put_do_put_str_wchar
@ thiscall -arch=i386 ?do_put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAAVios_base@2@_WO@Z money_put_do_put_ldouble_wchar
@ cdecl -arch=win64 ?do_put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@MEBA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAEAVios_base@2@_WO@Z money_put_do_put_ldouble_wchar
@ thiscall -arch=i386 ?do_thousands_sep@?$_Mpunct@D@std@@MBEDXZ mpunct_do_thousands_sep_char
@ cdecl -arch=win64 ?do_thousands_sep@?$_Mpunct@D@std@@MEBADXZ mpunct_do_thousands_sep_char
@ thiscall -arch=i386 ?do_thousands_sep@?$_Mpunct@G@std@@MBEGXZ mpunct_do_thousands_sep_short
@ cdecl -arch=win64 ?do_thousands_sep@?$_Mpunct@G@std@@MEBAGXZ mpunct_do_thousands_sep_short
@ thiscall -arch=i386 ?do_thousands_sep@?$_Mpunct@_W@std@@MBE_WXZ mpunct_do_thousands_sep_wchar
@ cdecl -arch=win64 ?do_thousands_sep@?$_Mpunct@_W@std@@MEBA_WXZ mpunct_do_thousands_sep_wchar
@ thiscall -arch=i386 ?frac_digits@?$_Mpunct@D@std@@QBEHXZ mpunct_frac_digits_char
@ cdecl -arch=win64 ?frac_digits@?$_Mpunct@D@std@@QEBAHXZ mpunct_frac_digits_char
@ thiscall -arch=i386 ?frac_digits@?$_Mpunct@G@std@@QBEHXZ mpunct_frac_digits_short
@ cdecl -arch=win64 ?frac_digits@?$_Mpunct@G@std@@QEBAHXZ mpunct_frac_digits_short
@ thiscall -arch=i386 ?frac_digits@?$_Mpunct@_W@std@@QBEHXZ mpunct_frac_digits_wchar
@ cdecl -arch=win64 ?frac_digits@?$_Mpunct@_W@std@@QEBAHXZ mpunct_frac_digits_wchar
@ thiscall -arch=i386 ?get@?$messages@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHABV32@@Z messages_get_char
@ cdecl -arch=win64 ?get@?$messages@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHAEBV32@@Z messages_get_char
@ thiscall -arch=i386 ?get@?$messages@G@std@@QBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@HHHABV32@@Z messages_get_short
@ cdecl -arch=win64 ?get@?$messages@G@std@@QEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@HHHAEBV32@@Z messages_get_short
@ thiscall -arch=i386 ?get@?$messages@_W@std@@QBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@HHHABV32@@Z messages_get_wchar
@ cdecl -arch=win64 ?get@?$messages@_W@std@@QEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@HHHAEBV32@@Z messages_get_wchar
@ thiscall -arch=i386 ?get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z money_get_get_ldouble_char
@ cdecl -arch=win64 ?get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAO@Z money_get_get_ldouble_char
@ thiscall -arch=i386 ?get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_get_get_str_char
@ cdecl -arch=win64 ?get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_get_get_str_char
@ thiscall -arch=i386 ?get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z money_get_get_ldouble_short
@ cdecl -arch=win64 ?get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAO@Z money_get_get_ldouble_short
@ thiscall -arch=i386 ?get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_get_get_str_short
@ cdecl -arch=win64 ?get@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_get_get_str_short
@ thiscall -arch=i386 ?get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z money_get_get_ldouble_wchar
@ cdecl -arch=win64 ?get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAO@Z money_get_get_ldouble_wchar
@ thiscall -arch=i386 ?get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_get_get_str_wchar
@ cdecl -arch=win64 ?get@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_get_get_str_wchar
@ thiscall -arch=i386 ?get_date@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_get_date
@ cdecl -arch=win64 ?get_date@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_get_date
@ thiscall -arch=i386 ?get_monthname@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_get_monthname
@ cdecl -arch=win64 ?get_monthname@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_get_monthname
@ thiscall -arch=i386 ?get_time@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_get_time
@ cdecl -arch=win64 ?get_time@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_get_time
@ thiscall -arch=i386 ?get_weekday@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_get_weekday
@ cdecl -arch=win64 ?get_weekday@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_get_weekday
@ thiscall -arch=i386 ?get_year@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AAVios_base@2@AAHPAUtm@@@Z time_get_wchar_get_year
@ cdecl -arch=win64 ?get_year@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@GU?$char_traits@G@std@@@2@V32@0AEAVios_base@2@AEAHPEAUtm@@@Z time_get_wchar_get_year
@ thiscall -arch=i386 ?grouping@?$_Mpunct@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_grouping_char
@ cdecl -arch=win64 ?grouping@?$_Mpunct@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_grouping_char
@ thiscall -arch=i386 ?grouping@?$_Mpunct@G@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_grouping_short
@ cdecl -arch=win64 ?grouping@?$_Mpunct@G@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_grouping_short
@ thiscall -arch=i386 ?grouping@?$_Mpunct@_W@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_grouping_wchar
@ cdecl -arch=win64 ?grouping@?$_Mpunct@_W@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_grouping_wchar
@ extern ?id@?$messages@D@std@@2V0locale@2@A messages_id_char
@ extern ?id@?$messages@G@std@@2V0locale@2@A messages_id_short
@ extern ?id@?$messages@_W@std@@2V0locale@2@A messages_id_wchar
@ extern ?id@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A money_get_id_char
@ extern ?id@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@2V0locale@2@A money_get_id_short
@ extern ?id@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@2V0locale@2@A money_get_id_wchar
@ extern ?id@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A money_put_id_char
@ extern ?id@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@2V0locale@2@A money_put_id_short
@ extern ?id@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@2V0locale@2@A money_put_id_wchar
@ extern ?id@?$moneypunct@D$00@std@@2V0locale@2@A moneypunct_intl_id_char
@ extern ?id@?$moneypunct@D$0A@@std@@2V0locale@2@A moneypunct_id_char
@ extern ?id@?$moneypunct@G$00@std@@2V0locale@2@A moneypunct_intl_id_short
@ extern ?id@?$moneypunct@G$0A@@std@@2V0locale@2@A moneypunct_id_short
@ extern ?id@?$moneypunct@_W$00@std@@2V0locale@2@A moneypunct_intl_id_wchar
@ extern ?id@?$moneypunct@_W$0A@@std@@2V0locale@2@A moneypunct_id_wchar
@ extern ?id@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@2V0locale@2@A time_get_short_id
@ extern ?intl@?$moneypunct@D$00@std@@2_NB moneypunct_intl_true_char
@ extern ?intl@?$moneypunct@D$0A@@std@@2_NB moneypunct_intl_false_char
@ extern ?intl@?$moneypunct@G$00@std@@2_NB moneypunct_intl_true_short
@ extern ?intl@?$moneypunct@G$0A@@std@@2_NB moneypunct_intl_false_short
@ extern ?intl@?$moneypunct@_W$00@std@@2_NB moneypunct_intl_true_wchar
@ extern ?intl@?$moneypunct@_W$0A@@std@@2_NB moneypunct_intl_false_wchar
@ thiscall -arch=i386 ?neg_format@?$_Mpunct@D@std@@QBE?AUpattern@money_base@2@XZ mpunct_neg_format_char
@ cdecl -arch=win64 ?neg_format@?$_Mpunct@D@std@@QEBA?AUpattern@money_base@2@XZ mpunct_neg_format_char
@ thiscall -arch=i386 ?neg_format@?$_Mpunct@G@std@@QBE?AUpattern@money_base@2@XZ mpunct_neg_format_short
@ cdecl -arch=win64 ?neg_format@?$_Mpunct@G@std@@QEBA?AUpattern@money_base@2@XZ mpunct_neg_format_short
@ thiscall -arch=i386 ?neg_format@?$_Mpunct@_W@std@@QBE?AUpattern@money_base@2@XZ mpunct_neg_format_wchar
@ cdecl -arch=win64 ?neg_format@?$_Mpunct@_W@std@@QEBA?AUpattern@money_base@2@XZ mpunct_neg_format_wchar
@ thiscall -arch=i386 ?negative_sign@?$_Mpunct@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_negative_sign_char
@ cdecl -arch=win64 ?negative_sign@?$_Mpunct@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_negative_sign_char
@ thiscall -arch=i386 ?negative_sign@?$_Mpunct@G@std@@QBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_negative_sign_short
@ cdecl -arch=win64 ?negative_sign@?$_Mpunct@G@std@@QEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_negative_sign_short
@ thiscall -arch=i386 ?negative_sign@?$_Mpunct@_W@std@@QBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_negative_sign_wchar
@ cdecl -arch=win64 ?negative_sign@?$_Mpunct@_W@std@@QEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_negative_sign_wchar
@ thiscall -arch=i386 ?open@?$messages@D@std@@QBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z messages_open_char
@ cdecl -arch=win64 ?open@?$messages@D@std@@QEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z messages_open_char
@ thiscall -arch=i386 ?open@?$messages@G@std@@QBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z messages_open_short
@ cdecl -arch=win64 ?open@?$messages@G@std@@QEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z messages_open_short
@ thiscall -arch=i386 ?open@?$messages@_W@std@@QBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z messages_open_wchar
@ cdecl -arch=win64 ?open@?$messages@_W@std@@QEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z messages_open_wchar
@ thiscall -arch=i386 ?pos_format@?$_Mpunct@D@std@@QBE?AUpattern@money_base@2@XZ mpunct_pos_format_char
@ cdecl -arch=win64 ?pos_format@?$_Mpunct@D@std@@QEBA?AUpattern@money_base@2@XZ mpunct_pos_format_char
@ thiscall -arch=i386 ?pos_format@?$_Mpunct@G@std@@QBE?AUpattern@money_base@2@XZ mpunct_pos_format_short
@ cdecl -arch=win64 ?pos_format@?$_Mpunct@G@std@@QEBA?AUpattern@money_base@2@XZ mpunct_pos_format_short
@ thiscall -arch=i386 ?pos_format@?$_Mpunct@_W@std@@QBE?AUpattern@money_base@2@XZ mpunct_pos_format_wchar
@ cdecl -arch=win64 ?pos_format@?$_Mpunct@_W@std@@QEBA?AUpattern@money_base@2@XZ mpunct_pos_format_wchar
@ thiscall -arch=i386 ?positive_sign@?$_Mpunct@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_positive_sign_char
@ cdecl -arch=win64 ?positive_sign@?$_Mpunct@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ mpunct_positive_sign_char
@ thiscall -arch=i386 ?positive_sign@?$_Mpunct@G@std@@QBE?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_positive_sign_short
@ cdecl -arch=win64 ?positive_sign@?$_Mpunct@G@std@@QEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@XZ mpunct_positive_sign_short
@ thiscall -arch=i386 ?positive_sign@?$_Mpunct@_W@std@@QBE?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_positive_sign_wchar
@ cdecl -arch=win64 ?positive_sign@?$_Mpunct@_W@std@@QEBA?AV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@XZ mpunct_positive_sign_wchar
@ thiscall -arch=i386 ?put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_put_put_str_char
@ cdecl -arch=win64 ?put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAEAVios_base@2@DAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z money_put_put_str_char
@ thiscall -arch=i386 ?put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DO@Z money_put_put_ldouble_char
@ cdecl -arch=win64 ?put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAEAVios_base@2@DO@Z money_put_put_ldouble_char
@ thiscall -arch=i386 ?put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAAVios_base@2@GABV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_put_put_str_short
@ cdecl -arch=win64 ?put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAEAVios_base@2@GAEBV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@2@@Z money_put_put_str_short
@ thiscall -arch=i386 ?put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAAVios_base@2@GO@Z money_put_put_ldouble_short
@ cdecl -arch=win64 ?put@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@GU?$char_traits@G@std@@@2@V32@_NAEAVios_base@2@GO@Z money_put_put_ldouble_short
@ thiscall -arch=i386 ?put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAAVios_base@2@_WABV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_put_put_str_wchar
@ cdecl -arch=win64 ?put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAEAVios_base@2@_WAEBV?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@2@@Z money_put_put_str_wchar
@ thiscall -arch=i386 ?put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAAVios_base@2@_WO@Z money_put_put_ldouble_wchar
@ cdecl -arch=win64 ?put@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@2@V32@_NAEAVios_base@2@_WO@Z money_put_put_ldouble_wchar
@ thiscall -arch=i386 ?thousands_sep@?$_Mpunct@D@std@@QBEDXZ mpunct_thousands_sep_char
@ cdecl -arch=win64 ?thousands_sep@?$_Mpunct@D@std@@QEBADXZ mpunct_thousands_sep_char
@ thiscall -arch=i386 ?thousands_sep@?$_Mpunct@G@std@@QBEGXZ mpunct_thousands_sep_short
@ cdecl -arch=win64 ?thousands_sep@?$_Mpunct@G@std@@QEBAGXZ mpunct_thousands_sep_short
@ thiscall -arch=i386 ?thousands_sep@?$_Mpunct@_W@std@@QBE_WXZ mpunct_thousands_sep_wchar
@ cdecl -arch=win64 ?thousands_sep@?$_Mpunct@_W@std@@QEBA_WXZ mpunct_thousands_sep_wchar
@ cdecl _Dnorm _Dnorm
@ cdecl _Dtentox _Dtentox
@ cdecl _Dunscale _Dunscale
@ cdecl _FDnorm _FDnorm
@ cdecl _FDtentox _FDtentox
@ cdecl _FDunscale _FDunscale
@ extern _FRteps tcos__FRteps
@ extern _FXbig tcos__FXbig
@ cdecl _LDtentox _LDtentox
@ cdecl _LDunscale _LDunscale
@ cdecl _LExp _LExp
@ cdecl _LPoly _LPoly
@ extern _LRteps tcos__LRteps
@ extern _LXbig tcos__LXbig
@ cdecl _Mtxdst _Mtxdst
@ cdecl _Mtxinit _Mtxinit
@ cdecl _Mtxlock _Mtxlock
@ cdecl _Mtxunlock _Mtxunlock
@ cdecl _Once _Once
@ cdecl _Poly _Poly
@ extern _Rteps tcos__Rteps
@ cdecl _Stoflt _Stoflt
@ cdecl _Stopfx _Stopfx
@ cdecl _Stoxflt _Stoxflt
@ extern _Xbig tcos__Xbig
@ cdecl __Stodx _Stodx
@ cdecl __Stofx _Stofx
@ cdecl __Stoldx _Stodx
@ cdecl __Wcrtomb_lk _Wcrtomb
