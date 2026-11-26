# Test directory
PROJECT("freeDiameter tests" C)

# give the possibility to configure the timeout duration for the tests
OPTION(TEST_TIMEOUT "Timeout for the tests, in seconds (default: 120)?")
IF(TEST_TIMEOUT)
	ADD_DEFINITIONS(-DTEST_TIMEOUT=${TEST_TIMEOUT})
ENDIF(TEST_TIMEOUT)

# default command line for the tests
OPTION(OPT_TEST_ARGUMENTS "Specify the default arguments for the tests" OFF)
IF(OPT_TEST_ARGUMENTS)
	SET(TEST_ARGUMENTS ${OPT_TEST_ARGUMENTS})
ELSE(OPT_TEST_ARGUMENTS)
	SET(TEST_ARGUMENTS "")
ENDIF(OPT_TEST_ARGUMENTS)


#############################
# List the test cases
SET(TEST_LIST
	testsctp
	testostr
	testfifo
	testpeers
	testdict
	testmesg
	testmesg_stress
	testsess
	testdisp
	testcnx
	testcnx_big_msg_usrsctp
	testcnx_binary_msg_usrsctp
	testcnx_echo_msg_usrsctp
	testcnx_multiple_msg_usrsctp
	testcnx_disconnect_usrsctp
	testcnx_destroy_callback_usrsctp
	testcnx_repeat_usrsctp
	testcnx_invalid_input_usrsctp
	testcnx_close_receiving_usrsctp
	testcnx_streams_usrsctp
	testcnx_send_accept_close_usrsctp
	testcnx_fragments_usrsctp
	testcnx_associations_usrsctp
	testloadext
)

#############################
# Some parameters for the tests

ADD_DEFINITIONS(-DTEST_DEBUG)
ADD_DEFINITIONS(-DBUILD_DIR="${CMAKE_BINARY_DIR}")

INCLUDE_DIRECTORIES( "../libfdproto" )
INCLUDE_DIRECTORIES( "../libfdcore" )
INCLUDE_DIRECTORIES(${LFDCORE_INCLUDES})
# testcnx_usrsctp.h includes libfdcore/sctp_usrsctp.c to reach the backend internals
IF(USE_USRSCTP)
	INCLUDE_DIRECTORIES( "${CMAKE_SOURCE_DIR}/usrsctp/usrsctplib" )
ENDIF(USE_USRSCTP)


SET(testcnx_ADDITIONAL_LIB  ${CLOCK_GETTIME_LIBS})
SET(testfifo_ADDITIONAL_LIB ${CLOCK_GETTIME_LIBS})
SET(testsess_ADDITIONAL_LIB ${CLOCK_GETTIME_LIBS})
SET(testloadext_ADDITIONAL_LIB ${CMAKE_DL_LIBS})
SET(testmesg_stress_ADDITIONAL_LIB ${CLOCK_GETTIME_LIBS} ${CMAKE_DL_LIBS})

##############################
# App_acct test

IF(BUILD_APP_ACCT OR ALL_EXTENSIONS)
	OPTION(TEST_APP_ACCT "Test app_acct extension? (Requires a configured database, see testappacct.c for details)" OFF)
	IF(TEST_APP_ACCT)
	
		OPTION(TEST_APP_ACCT_CONNINFO "The connection string to the database")
		IF(TEST_APP_ACCT_CONNINFO)
			ADD_DEFINITIONS(-DTEST_CONNINFO="${TEST_APP_ACCT_CONNINFO}")
		ENDIF(TEST_APP_ACCT_CONNINFO)
	
		SET(TEST_LIST ${TEST_LIST} testappacct)

		# Extension dependencies
		FIND_PACKAGE(PostgreSQL REQUIRED)
		INCLUDE_DIRECTORIES(${POSTGRESQL_INCLUDE_DIR})
		SET(testappacct_ADDITIONAL_LIB ${POSTGRESQL_LIBRARIES})

		# List of source files, copied from the extension CMakeLists.
		BISON_FILE(../extensions/app_acct/acct_conf.y)
		FLEX_FILE(../extensions/app_acct/acct_conf.l)
		#SET_SOURCE_FILES_PROPERTIES(lex.acct_conf.c acct_conf.tab.c PROPERTIES COMPILE_FLAGS "-I ${CMAKE_CURRENT_SOURCE_DIR}")
		
		SET( APP_ACCT_SRC
			app_acct.h
			app_acct.c
			acct_db.c
			acct_records.c
		)
		SET( APP_ACCT_SRC_GEN
			lex.acct_conf.c
			acct_conf.tab.c
			acct_conf.tab.h
		)

		# The extension headers
		INCLUDE_DIRECTORIES( "../extensions/app_acct" )

		SET(testappacct_ADDITIONAL "")

		FOREACH( SRC_FILE ${APP_ACCT_SRC})
		   SET(testappacct_ADDITIONAL ${testappacct_ADDITIONAL} "../extensions/app_acct/${SRC_FILE}")
		ENDFOREACH(SRC_FILE)

		FOREACH( SRC_FILE ${APP_ACCT_SRC_GEN})
		   SET(testappacct_ADDITIONAL ${testappacct_ADDITIONAL} "${CMAKE_CURRENT_BINARY_DIR}/../extensions/app_acct/${SRC_FILE}")
		ENDFOREACH(SRC_FILE)

	ENDIF(TEST_APP_ACCT)
ENDIF(BUILD_APP_ACCT OR ALL_EXTENSIONS)


#############################
# Compile each test
FOREACH( TEST ${TEST_LIST} )
   ADD_EXECUTABLE(${TEST} ${TEST}.c tests.h ${${TEST}_ADDITIONAL})
   TARGET_LINK_LIBRARIES(${TEST} libfdproto libfdcore ${GNUTLS_LIBRARIES} ${GCRYPT_LIBRARY} ${${TEST}_ADDITIONAL_LIB})
   ADD_TEST(${TEST} ${EXECUTABLE_OUTPUT_PATH}/${TEST} ${TEST_ARGUMENTS})
ENDFOREACH( TEST )

# End-to-end usrsctp tests spawn local freeDiameter daemons and require the
# host's usrsctp raw-IP setup to be usable. Keep them opt-in for regular builds.
OPTION(FD_USRSCTP_INTEGRATION_TESTS "Register local usrsctp daemon integration tests with CTest" OFF)
SET(FD_USRSCTP_STRESS_COUNT "100" CACHE STRING "Number of request/answer pairs in the CTest usrsctp stress test")
IF(USE_USRSCTP AND FD_USRSCTP_INTEGRATION_TESTS)
	SET(FD_INTEGRATION_DIR "${CMAKE_SOURCE_DIR}/tests/integration")
	ADD_TEST(NAME usrsctp_integration_basic
		COMMAND bash "${FD_INTEGRATION_DIR}/test-basic.sh")
	ADD_TEST(NAME usrsctp_integration_stress
		COMMAND bash "${FD_INTEGRATION_DIR}/test-stress.sh" "${FD_USRSCTP_STRESS_COUNT}")
	ADD_TEST(NAME usrsctp_integration_reconnect
		COMMAND bash "${FD_INTEGRATION_DIR}/test-reconnect.sh")
	ADD_TEST(NAME usrsctp_integration_fragmentation
		COMMAND bash "${FD_INTEGRATION_DIR}/test-fragmentation.sh")
	ADD_TEST(NAME usrsctp_integration_concurrent
		COMMAND bash "${FD_INTEGRATION_DIR}/test-concurrent.sh")
	SET_PROPERTY(TEST usrsctp_integration_basic usrsctp_integration_stress
		usrsctp_integration_reconnect usrsctp_integration_fragmentation
		usrsctp_integration_concurrent PROPERTY RUN_SERIAL TRUE)
	SET_PROPERTY(TEST usrsctp_integration_basic usrsctp_integration_stress
		usrsctp_integration_reconnect usrsctp_integration_fragmentation
		usrsctp_integration_concurrent PROPERTY TIMEOUT 900)
	SET_PROPERTY(TEST usrsctp_integration_basic usrsctp_integration_stress
		usrsctp_integration_reconnect usrsctp_integration_fragmentation
		usrsctp_integration_concurrent PROPERTY WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
	SET_PROPERTY(TEST usrsctp_integration_basic usrsctp_integration_stress
		usrsctp_integration_reconnect usrsctp_integration_fragmentation
		usrsctp_integration_concurrent PROPERTY ENVIRONMENT "FD_BUILD_DIR=${CMAKE_BINARY_DIR}")
ENDIF()

# The whitebox usrsctp tests include libfdcore/sctp_usrsctp.c (see testcnx_usrsctp.h), so the
# executable defines fd_usrsctp_ops a second time and interposes libfdcore's copy. Do not let
# AddressSanitizer instrument the executable's globals, or it aborts with an odr-violation.
IF(USE_USRSCTP AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
	FOREACH( T ${TEST_LIST} )
		IF(T MATCHES "^testcnx_.*_usrsctp$")
			TARGET_COMPILE_OPTIONS(${T} PRIVATE --param=asan-globals=0)
		ENDIF()
	ENDFOREACH( T )
ENDIF()


#############################
####
## INSTALL section ##

# we do not install the tests
