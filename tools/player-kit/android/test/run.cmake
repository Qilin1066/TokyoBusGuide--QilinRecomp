# The Android app's plain-Java logic on a desktop JDK (ctest android_logic_test):
#   cmake -DJAVAC=<javac> -DJAVA=<java> -DSOURCE=<repo> -DOUT=<folder> -P run.cmake
set(app "${SOURCE}/tools/player-kit/android/app/src/main/java/io/github/qilin1066/tokyobus")
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${JAVAC}" -encoding UTF-8 -Xlint:all -Werror -d "${OUT}"
                        "${app}/Work.java" "${app}/SaveBackup.java" "${app}/WholeZip.java" "${app}/ObjectCache.java" "${app}/LostSource.java"
                        "${SOURCE}/tools/player-kit/android/test/LostSourceTest.java"
                        "${SOURCE}/tools/player-kit/android/test/WorkTest.java" "${SOURCE}/tools/player-kit/android/test/SaveBackupTest.java"
                        "${SOURCE}/tools/player-kit/android/test/ObjectCacheTest.java"
                RESULT_VARIABLE compiled)
if(NOT compiled EQUAL 0)
    message(FATAL_ERROR "javac failed (${compiled})")
endif()
execute_process(COMMAND "${JAVA}" -cp "${OUT}" io.github.qilin1066.tokyobus.LostSourceTest RESULT_VARIABLE ran)
if(NOT ran EQUAL 0)
    message(FATAL_ERROR "LostSourceTest failed (${ran})")
endif()
execute_process(COMMAND "${JAVA}" -cp "${OUT}" io.github.qilin1066.tokyobus.WorkTest RESULT_VARIABLE ran)
if(NOT ran EQUAL 0)
    message(FATAL_ERROR "WorkTest failed (${ran})")
endif()
execute_process(COMMAND "${JAVA}" -cp "${OUT}" io.github.qilin1066.tokyobus.SaveBackupTest "${OUT}/files" RESULT_VARIABLE ran)
if(NOT ran EQUAL 0)
    message(FATAL_ERROR "SaveBackupTest failed (${ran})")
endif()
execute_process(COMMAND "${JAVA}" -cp "${OUT}" io.github.qilin1066.tokyobus.ObjectCacheTest "${OUT}/objects-test" RESULT_VARIABLE ran)
if(NOT ran EQUAL 0)
    message(FATAL_ERROR "ObjectCacheTest failed (${ran})")
endif()
