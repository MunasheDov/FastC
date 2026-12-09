
#include <string.h>
#include <math.h>
#include "forge.h"
#define MARSHAL_INTERNAL
#include "marshal.h"

extern void marshal_test_demo_micro();

boolean my_serialization_function(uint8 *data, size_t progress, size_t size, void *user)
{
	printf("Copying %u bytes of data to position %u\n", (uint)size, (uint)progress);
	return TRUE;
}

extern void marshal_handle_compute_header_signature(MarshalHandleHeader *h);
extern void marshal_test_perfomance();

int main(int argc, char **argv)
{
	MarshalAccessReturnCode optional_error_code;
	MarshalHandleHeader *h;
	char string_buffer[64];
	uint type_id = 0;
	uint i = 0;




// Eskil Steenberg Hald
	i += 0;











// data structures
	i += 0;












// Why is marshal Cool?
	i += 0;








/*
* seduce.h
* imagine.h
* betray.h;
* relinquish.h;
* forge.h
*/
i += 0;







// Not invented here
i += 0;









// Not invented here ... Recently
i += 0;










/* fomat design */
i += 0;









/* 	Structs
	File format
	Protocol
	API
	Language
	Struct */
i += 0;








/* Fromats are Communication Devices!*/
i += 0;










/*		Formats and standards.
small and really big world wide standard */
i += 0;










// making new formats is easy.
i += 0;










/* Formats are amazing
		(ISO 668) */
i += 0;









/* formats are sticky */
i += 0;










// Even bad formats are sticky (NTSC)
i += 0;











// Demo
i += 0;











printf("\n\n\n\n------------------------------\n\n\n\n");

h = marshal_handle_create_root(1024, "root", 0, "My demo");
marshal_struct_member_add(h, MARSHAL_TYPE_ROOT_STRUCT, MARSHAL_TYPE_INT32, 0, 1, "My_value", NULL, NULL, NULL);
marshal_int32_root_set(h, "My_value", 42);
printf("My value = %i\n", marshal_int32_root_get(h, "My_value", 0/* default return value*/, &optional_error_code));

i += 0;

marshal_print(h, NULL, FALSE);

i += 0;











{
	MarshalStructMembersHandle struct_member_handle;
	MarshalStructMember member;
	uint member_count;
	printf("Member list:\n");
	marshal_struct_get(h, MARSHAL_TYPE_ROOT_STRUCT, NULL, NULL, NULL, NULL, &member_count, &struct_member_handle);
	for(i = 0; i < member_count; i++)
	{
		marshal_struct_members(struct_member_handle, &member, 1, i);
		printf(" - %s\n", member.name);
	}
}
marshal_handle_free(h);

i += 0;















printf("\n\n\n\n------------------------------\n\n\n\n");

h = marshal_handle_create_root(1024, "root", 0, "My demo");
marshal_int32_root_set_create(h, "My_value", 42);
printf("My value = %i\n", marshal_int32_root_get(h, "My_value", 0/* default return value*/, &optional_error_code));

marshal_print(h, NULL, FALSE);
marshal_handle_free(h);

i += 0;

















printf("\n\n\n\n------------------------------\n\n\n\n");

h = marshal_handle_create_root(1024, "root", 0, "My demo");
marshal_int32_root_set_create(h, "My_value", 42);

printf("My value = %i\n", marshal_int32_root_get(h, "My_value", 0, &optional_error_code));
printf("No_value = %i\n", marshal_int32_root_get(h, "No_value", 1138, &optional_error_code));
printf("New_value = %i\n\n", marshal_int32_root_get_create(h, "New_value", 2600, &optional_error_code));

marshal_print(h, NULL, FALSE);
marshal_handle_free(h);

i += 0;

















// Types
i += 0;



















typedef enum{
	MARSHAL_TYPE_INT8 = 0, /* Signed integers */
	MARSHAL_TYPE_INT16 = 1,
	MARSHAL_TYPE_INT32 = 2,
	MARSHAL_TYPE_INT64 = 3,
	MARSHAL_TYPE_UINT8 = 4, /* Unsigned integers*/
	MARSHAL_TYPE_UINT16 = 5,
	MARSHAL_TYPE_UINT32 = 6,
	MARSHAL_TYPE_UINT64 = 7,
	MARSHAL_TYPE_BOUND_UINT8 = 8, /* bound values are integer representations of 0 - 1. Usefull for things like colors. */
	MARSHAL_TYPE_BOUND_UINT16 = 9,
	MARSHAL_TYPE_BOUND_UINT32 = 10,
	MARSHAL_TYPE_BOUND_UINT64 = 11,
	MARSHAL_TYPE_REAL16 = 12, /* Floating point values */
	MARSHAL_TYPE_REAL32 = 13,
	MARSHAL_TYPE_REAL64 = 14,
	MARSHAL_TYPE_BOOLEAN = 15, /* True or false values. Stored as bytes */
	MARSHAL_TYPE_TEXT = 16, /* Null terminated C strings */
}MarshalTypeReduced;

i += 0;



















// That is a lot things to support!
i += 0;















// Make it implementabel, and then fill the gaps with tooling.
i += 0;












// C anyone?
i += 0;














// dependablec.org
i += 0;













// Tooling is the answer.
i += 0;



















// Do as many things as possible but be easy to implement.

// The core is simple, the stuff on top can be enourmus.

// make sure the simple stuff is simple.
i += 0;

















printf("\n\n\n\n------------------------------\n\n\n\n");

h = marshal_handle_create_root(1024, "root", 0, "My demo");
marshal_int32_root_set_create(h, "My_value", 42);

printf("My value = %lli\n", marshal_int64_root_get(h, "My_value", 0, &optional_error_code));
printf("My value = %f\n", marshal_real64_root_get(h, "My_value", 0, &optional_error_code));

marshal_handle_free(h);

i += 0;
























// Any numer  <-> any number
// Any numer  <-> text.
 
// We have only one type:
// Text.
i += 0;






















printf("\n\n\n\n------------------------------\n\n\n\n");

h = marshal_handle_create_root(1024, "root", 0, "My demo");
marshal_int32_root_set_create(h, "My_value", 42);
marshal_text_root_set_create(h, "My_text", "Hello world");

printf("My_text = %s\n", marshal_text_root_get(h, "My_text", "No text found", &optional_error_code));

printf("No_text = %s\n", marshal_text_root_get(h, "No_text", "No text found", &optional_error_code));

printf("My value = %s\n", marshal_text_root_get(h, "My_value", "No text found", &optional_error_code));

printf("My value buffer = %s\n", marshal_text_root_get_buffer(h, "My_value", "No text found", string_buffer, &optional_error_code));

marshal_handle_free(h);
i += 0;










// A good format is a format where things can be abstracted.
// If you dont care about types you dont have to.
i += 0;
















// Lost of generated funstion!
i += 0;


















// Enum Demo.
i += 0;





















printf("\n\n\n\n------------------------------\n\n\n\n");
{
	char *enum_names[4] = {"Cold", "Cool", "Hot", "Unbearable"};
	uint16 values[4] = {263, 272, 297, 308};
	MarshalTypeID my_weather_enum_type, value_type;

	h = marshal_handle_create_root(1024, "root", 0, "My enum demo");
	my_weather_enum_type = marshal_enum_allocate(h, "Some like it", 4, enum_names, values, MARSHAL_TYPE_UINT16);
	marshal_enum_slot_root_set_create(h, "My_enum", 2, my_weather_enum_type);

	printf("My value = %f\n", marshal_real64_root_get(h, "My_enum", 0, &optional_error_code));
	printf("My value = %s\n", marshal_text_root_get(h, "My_enum", "No text found", &optional_error_code));

	{
		char *output_name, *output_enum_names[256];
		MarshalEnumValueBuffer output_values;
		marshal_enum_get(h, my_weather_enum_type, &output_name, output_enum_names, &value_type, &output_values);
		i += 0;
	}

	marshal_print(h, NULL, FALSE);
}
i += 0;















// Formats
// Washing machine. 
i += 0;



















// Number 
// text 
// Select
i += 0;





















// Separtion of data and structure
i += 0;



















// Structure vs semantic.
i += 0;




















// EU vs US policy.
i += 0;


















// units.
i += 0;

















typedef enum{
	MARSHAL_MEMBER_UNIT_NONE,
	MARSHAL_MEMBER_UNIT_DATE,
	MARSHAL_MEMBER_UNIT_TIME_OF_DAY,
	MARSHAL_MEMBER_UNIT_NAME,
	MARSHAL_MEMBER_UNIT_SUBJECT,
	MARSHAL_MEMBER_UNIT_AUTHOR,
	MARSHAL_MEMBER_UNIT_PUBLISHER,
	MARSHAL_MEMBER_UNIT_SOURCE,
	MARSHAL_MEMBER_UNIT_LANUAGE,
	MARSHAL_MEMBER_UNIT_TAG,
	MARSHAL_MEMBER_UNIT_CONTENT,
	MARSHAL_MEMBER_UNIT_URL,
	MARSHAL_MEMBER_UNIT_EMAIL_ADDRESS,
	MARSHAL_MEMBER_UNIT_FILE_PATH,
	MARSHAL_MEMBER_UNIT_RATING,
	MARSHAL_MEMBER_UNIT_MESSAGE_TEXT,
	MARSHAL_MEMBER_UNIT_MATRIX,
	MARSHAL_MEMBER_UNIT_MARKDOWN,
	MARSHAL_MEMBER_UNIT_IMAGE,
	MARSHAL_MEMBER_UNIT_RGBS_RED,
	MARSHAL_MEMBER_UNIT_RGBS_GREEN,
	MARSHAL_MEMBER_UNIT_RGBS_BLUE,
	MARSHAL_MEMBER_UNIT_ALPHA,
	MARSHAL_MEMBER_UNIT_ACES_RED,
	MARSHAL_MEMBER_UNIT_ACES_GREEN,
	MARSHAL_MEMBER_UNIT_ACES_BLUE,
	MARSHAL_MEMBER_UNIT_SOUND_SAMPLES,
	MARSHAL_MEMBER_UNIT_DEFINED_COUNT
}MarshalMemberUnitsDefined;
i += 0;





















/* 
   BASE SI units:
	Time				: second	: s
	Length				: metre		: m
	Mass				: kilogram	: kg
	Electic Current		: ampere	: A
	Temerature			: kelvin	: K
	Ammount of substance: mole		: mol
	luminous intencity	: candela	: cd
*/
i += 0;












//	Acceleration : m / s ^ 2
i += 0;
















// Acceleration : m * s ^ -2
i += 0;












// Acceleration : m ^ 1 * s ^ -2
i += 0;















// Acceleration : m ^ 1 * s ^ -2 * kg ^ 0 * A ^ 0 * K ^ 0 * mol ^ 0 * cd
i += 0;
















// 3 * 8 bits 25 bits. 1 256th of the available values.
i += 0;














/*
Area:			m ^ 2
Hz:				s ^ -1
Acceleration :	m * s^-2
Newton:			kg * m ^ 2 * s ^ −2
Tesla:			kg⋅s ^ −2⋅A ^ −1
*/
i += 0;














// ISO 4217 Currency

// SKR USD JPY
// 26 * 26 * 26

i += 0;














// Demo
i += 0;














// Pointers
i += 0;













// Arrays
i += 0;
















// increase coplexity, Lets reduce implementation burden.
i += 0;















// Multiple dimentions ?
i += 0;

















// Folds
i += 0;















//  Keep a root.
//	Connect everything to the root.
i += 0;

















//	typed pointers;
{
	enum{
		MARSHAL_TYPE_CUSTOM_ID_OFFSET_STRUCT = 0,
		MARSHAL_TYPE_CUSTOM_ID_OFFSET_UNION = 1,
		MARSHAL_TYPE_CUSTOM_ID_OFFSET_ENUM_ORDERD = 2,
		MARSHAL_TYPE_CUSTOM_ID_OFFSET_ENUM_UNORDERD = 3,
		MARSHAL_TYPE_CUSTOM_ID_FUTURE_EXTENTION_4 = 4,
		MARSHAL_TYPE_CUSTOM_ID_FUTURE_EXTENTION_5 = 5,
		MARSHAL_TYPE_CUSTOM_ID_FUTURE_EXTENTION_6 = 6,
		MARSHAL_TYPE_CUSTOM_ID_FUTURE_EXTENTION_7 = 7,
		MARSHAL_TYPE_CUSTOM_ID_COUNT = 8,
	}marshal_type_cusom_category;


	if(type_id > MARSHAL_TYPE_CUSTOM_ID_START)
		marshal_type_cusom_category = type_id & MARSHAL_TYPE_CUSTOM_ID_MASK;

	#define MARSHAL_TYPE_ROOT_STRUCT MARSHAL_TYPE_CUSTOM_ID_START
	#define MARSHAL_ALLOCATION_ROOT_ID 1
}
i += 0;



















//  Keep a root.
//	Connect everything to the root.
i += 0;





















printf("\n\n\n\n------------------------------\n\n\n\n");

{
	MarshalTypeID union_members[4] = {MARSHAL_TYPE_POINTER_NUMBER, MARSHAL_TYPE_POINTER_TEXT, 1024, 1024 + 8};
	MarshalTypeID my_union;
	MarshalAllocationID allocation_id;

	h = marshal_handle_create_root(1024, "root", 0, "My enum demo");
	my_union = marshal_union_allocate(h, "MyUnion", 4, union_members);

	marshal_print(h, NULL, FALSE);
	marshal_struct_member_add(h, MARSHAL_TYPE_ROOT_STRUCT, my_union, 0, 1, "my_union", NULL, NULL, NULL);
	if(marshal_allocation_allocate(h, 40, MARSHAL_TYPE_TEXT, &allocation_id, NULL, 0, TRUE))
	{
		marshal_pointer_root_set(h, "my_union", allocation_id);
		marshal_text_root_set(h, "my_union", "Hello world");
		printf("my union is : %s\n", marshal_text_root_get(h, "my_union", "No text found", &optional_error_code));

	}

	marshal_print(h, NULL, FALSE);
	my_union += 0;
}
i += 0;


















{
	MarshalStructMember members[3];
	MarshalTypeID my_weather_type;
	MarshalAllocationID allocation_id;
	float vector[2];
	uint i;


	members[0].type = MARSHAL_TYPE_REAL32;
	members[0].unit = marshal_units_member_text_to_unit("K");
	members[0].vector = 1;
	members[0].name = "temperature";
	members[0].comment = "Ouside temperature.";
	members[0].has_default = FALSE;
	members[0].has_range = FALSE;

	members[1].type = MARSHAL_TYPE_REAL32;
	members[1].unit = marshal_units_member_text_to_unit("m/s");
	members[1].vector = 2;
	members[1].name = "Wind direction";
	members[1].comment = NULL;
	members[1].has_default = FALSE;
	members[1].has_range = FALSE;

	members[2].type = MARSHAL_TYPE_UINT32;
	members[2].unit = MARSHAL_MEMBER_UNIT_DATE;
	members[2].vector = 1;
	members[2].name = "Date";
	members[2].comment = "Measurment time.";
	members[2].has_default = FALSE;
	members[2].has_range = FALSE;

	h = marshal_handle_create_root(1024, "root", 0, "My weather demo");
	my_weather_type = marshal_struct_allocate(h, "Weather", "List of weater measurents over time", 0, 3, members);
	marshal_allocation_allocate(h, 10, my_weather_type, &allocation_id, NULL, 0, TRUE);

	marshal_pointer_root_set_create(h, "Measurments", allocation_id);
	marshal_text_root_set_create(h, "Site", "stockholm");

	for(i = 0; i < 10; i++)
	{
		marshal_real32_index_set(h, allocation_id, i, "temperature", 273.15 + sinf((float)i));
		vector[0] = sinf((float)i);
		vector[1] = cosf((float)i);
		marshal_real32_index_vector_set(h, allocation_id, i, "Wind direction", vector, 2);
		marshal_uint64_index_set(h, allocation_id, i, "Date", 26 * 365 * 24 * 60 * 60 + i);
	}

	marshal_print(h, NULL, FALSE);

	i += 0;

}













// Now might be a really good time to serialize.
i += 0;














printf("\n\n\n\n------------------------------\n\n\n\n");

if(marshal_handle_write_to_file(h, "My_file.marshal"))
	printf("Managed to write a file!\n");

marshal_handle_free(h);

h = marshal_handle_read_file("My_file.marshal", 1024, MARSHAL_VL_VERIFY);

if(h != NULL)
	marshal_print(h, NULL, FALSE);
i += 0;


















printf("\n\n\n\n------------------------------\n\n\n\n");

if(h != NULL)
{
	FILE *f;
	f = fopen("My_file.marshal", "wb");
	if(f != NULL)
		marshal_handle_write_to_handle(h, f);
}
i += 0;

















printf("\n\n\n\n------------------------------\n\n\n\n");

{
	size_t i, size;
	uint8 *data;
	size = marshal_handle_write_buffer_size(h);
	data = malloc(size);
	marshal_handle_write_buffer(h, data);

	printf("array[%u] = {%u", (uint)size, (uint)data[0]);
	for(i = 1; i < size; i++)
		printf(", %u", (uint)data[i]);
	printf("};");
}
i += 0;















printf("\n\n\n\n------------------------------\n\n\n\n");

{
	boolean(*func)(uint8 * data, size_t progress, size_t size, void *user) = my_serialization_function;

	marshal_handle_write_function(h, my_serialization_function, NULL);

}
i += 0;




















// Now might be a really good time to serialize.
// Thats my secret. Im always serialized.
i += 0;
















h = marshal_handle_create_root(1024, "root", 0, "My demo");
marshal_print(h, NULL, FALSE);
marshal_text_root_set_create(h, "Life Goal", "Hack the planet");

printf("Message: %s\n", marshal_text_root_get(h, "Life Goal", "Not found", NULL));
i += 0;














// Complex YES
// Fast YES
i += 0;




















// This is NOT Json
// But its inspired by me trying to implementing Json
i += 0;



















// The binary serailizatin is the format.
i += 0;















// The format is designed to be able to be fast
i += 0;

















/*

Packing:

Struct header:

uint8 = has_comment << 4 | MARSHAL_BT_STRUCT
uint16 = type_id // Types are 16 bits. (up from 10)
uint8 = unit
uint24 = struct_size
uint8 = header_size - MARSHAL_STRUCT_MIN_SIZE
string = name // all strings are null terminated!
if(has_comment)
	string = comment

// try to store only once.
*/
i += 0;





















/*
Struct members:

uint8 = (type > 255) << 0 |  (first for a reason!)
		(unit_size) << 1 |
		(comment enabled) << 3 |
		(range enabled) << 4 |
		(default enabled) << 5 |
		(member_size >> 8) << 6
uint8 = member_size & 255
uint8 = (size_of - 1)  implicit vector
if(type > 255)
	uint16 = type_id
else
	uint8 = type_id
string = name // never less than 4 bytes!
if(member->unit != 0)
{
	if(member->unit < 1 << 8)
		uint8 = unit
	else if(member->unit < 1 << 16)
		uint16 = unit
	else
		uint32 = unit
}
if(comment enabled)
	string = comment
if(default enabled)  // Parse backwards!!
	array[size_of] = default
if(range enabled)
	array[type_size * 2] = range

*/
i += 0;
























/*
	uint8 = MARSHAL_BT_ENUM_ORDERD / MARSHAL_BT_ENUM_UNORDERD
	uint16 = type
	uint16 = enum_size 
	uint8 = member_count - 1
	uint8_array[(member_count - 1) / 4] = jump_table (each byte is the length of 4 enum names)
	string = name
	array_of_strings = names
*/
i += 0;




















/*
	uint8 = MARSHAL_BT_UNION | (has_16bit_types << 3)
	uint16 = type_id
	uint8 = union_count_8bit
	string = name
	uint8_array[union_count_8bit] = union_member_array_8bit
	if(has_16bit_types)
	{
		uint16 = union_count_16bit
		uint16_array[union_count_16bit] = union_member_array_16bit
	}
*/
i += 0;





















/*
	uint8 = MARSHAL_BT_ALLOCATION | ((dimensions_count & 7) << 5))
	uint16 = type_id
	uint56 = content_size
	uint32 = allocation_id
	uint32_dimension_array[dimensions_count] = dimension_array
	... packed memory ....
*/
i += 0;



















printf("\n\n\n\n------------------------------\n\n\n\n");

{

	uint8 array[375] = {16, 64, 0, 0, 45, 0, 0, 20, 114, 111, 111, 116, 0, 77, 121, 32, 119, 101, 97, 116, 104, 101, 114, 32, 100, 101, 109, 111, 0, 0, 16, 3, 72, 77, 101, 97, 115, 117, 114, 109, 101, 110, 116, 115, 0, 16, 72, 0, 0, 142, 0, 0, 43, 87, 101, 97, 116, 104, 101, 114, 0, 76, 105, 115, 116, 32, 111, 102, 32, 119, 101, 97, 116, 101, 114, 32, 109, 101, 97, 115, 117, 114, 101, 110, 116, 115, 32, 111, 118, 101, 114, 32, 116, 105, 109, 101, 0, 14, 40, 3, 13, 116, 101, 109, 112, 101, 114, 97, 116, 117, 114, 101, 0, 36, 89, 19, 0, 79, 117, 115, 105, 100, 101, 32, 116, 101, 109, 112, 101, 114, 97, 116, 117, 114, 101, 46, 0, 6, 23, 7, 13, 87, 105, 110, 100, 32, 100, 105, 114, 101, 99, 116, 105, 111, 110, 0, 229, 72, 19, 0, 10, 27, 3, 6, 68, 97, 116, 101, 0, 1, 77, 101, 97, 115, 117, 114, 109, 101, 110, 116, 32, 116, 105, 109, 101, 46, 0, 4, 64, 0, 4, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 4, 72, 0, 160, 0, 0, 0, 0, 2, 0, 0, 0, 51, 147, 136, 67, 0, 0, 0, 0, 0, 0, 128, 63, 0, 59, 223, 48, 233, 254, 136, 67, 164, 106, 87, 63, 64, 81, 10, 63, 1, 59, 223, 48, 151, 7, 137, 67, 183, 199, 104, 63, 51, 17, 213, 190, 2, 59, 223, 48, 67, 165, 136, 67, 195, 129, 16, 62, 38, 112, 125, 191, 3, 59, 223, 48, 84, 50, 136, 67, 207, 189, 65, 191, 48, 85, 39, 191, 4, 59, 223, 48, 117, 24, 136, 67, 16, 124, 117, 191, 44, 60, 145, 62, 5, 59, 223, 48, 111, 111, 136, 67, 140, 15, 143, 190, 184, 205, 117, 63, 6, 59, 223, 48, 75, 231, 136, 67, 70, 48, 40, 63, 189, 255, 64, 63, 7, 59, 223, 48, 214, 17, 137, 67, 149, 70, 125, 63, 246, 253, 20, 190, 8, 59, 223, 48, 243, 199, 136, 67, 50, 1, 211, 62, 213, 63, 105, 191, 9, 59, 223, 48};

	uint8 *pointer;
	pointer = marshal_handle_pointer_get(h, 375);

	memcpy(pointer, array, 375);

	if(marshal_handle_pointer_return(h, 375, MARSHAL_VL_VERIFY))
		marshal_print(h, NULL, FALSE);

}
i += 0;



















// What about inserts?
i += 0;
















/// AAAAAAABBBBBBBBB
i += 0;

















// ->  CCCCCC
//       \/			  
// AAAAAAABBBBBBBBBBBB
i += 0;

















// ->  CCCCCC->    DDDDDD
//       \/			 \/
// AAAAAAABBBBBBBBBBBB
i += 0;




















// ->      ZERO_LENGTH
//        /          \
// AAAAAAABBBBBBBBBBBB
i += 0;























/*

	typedef struct{
		int count;
		int flex[1]; // Technicaly UB
	}FlexibleArray;
*/
i += 0;


















/*
	typedef struct{
		int flex[1];
		int count;
	}FlexibleArray;

	a.flex[2] = 42; // really UB!
*/
i += 0;

















/*
	typedef struct{
		int count;
		int flex[0]; // C89 Extention
	}FlexibleArray;
*/
i += 0;

























/*
	typedef struct{
		int count;
		int flex[]; // C99 Standard
	}FlexibleArray;
*/
i += 0;


















/*
	typedef struct{
		int count;
	}FlexibleArray;

	flex = (int*)&header[1];
*/
i += 0;





















typedef struct {
	void* next;
	size_t size;
	size_t start;
	size_t end;
	size_t allocated;
}MarshalMemoryInsertHead;

typedef struct {
	MarshalMemoryInsertHead* inserts;
	uint8* base_pointer;
	size_t base_size;
	size_t base_allocated;
	size_t size;
}MarshalHandleSection;

typedef struct {
	MarshalHandleSection sections[MARSHAL_BT_COUNT];
//	...
}MarshalHandleHeaderX;
i += 0;






















// That sound like a lot of allocations.
i += 0;





















typedef struct {
	void* next;
	uint32 allocated; // highest bit set means do not free
	uint32 used;
}MarshalPoolHeader;

typedef struct {
	MarshalHandleSection sections[MARSHAL_BT_COUNT];
//	...
	MarshalPoolHeader pool_memory;
}MarshalHandle;

/*
       POOL_MORE_MEMORY
        ^
        |
HEADER_POOL_MEMORY

*/
i += 0;





















// Great now it can be just one allocation!

// Or maybe...?
i += 0;






















printf("\n\n\n\n------------------------------\n\n\n\n");

{
	uint8 array[375] = {16, 64, 0, 0, 45, 0, 0, 20, 114, 111, 111, 116, 0, 77, 121, 32, 119, 101, 97, 116, 104, 101, 114, 32, 100, 101, 109, 111, 0, 0, 16, 3, 72, 77, 101, 97, 115, 117, 114, 109, 101, 110, 116, 115, 0, 16, 72, 0, 0, 142, 0, 0, 43, 87, 101, 97, 116, 104, 101, 114, 0, 76, 105, 115, 116, 32, 111, 102, 32, 119, 101, 97, 116, 101, 114, 32, 109, 101, 97, 115, 117, 114, 101, 110, 116, 115, 32, 111, 118, 101, 114, 32, 116, 105, 109, 101, 0, 14, 40, 3, 13, 116, 101, 109, 112, 101, 114, 97, 116, 117, 114, 101, 0, 36, 89, 19, 0, 79, 117, 115, 105, 100, 101, 32, 116, 101, 109, 112, 101, 114, 97, 116, 117, 114, 101, 46, 0, 6, 23, 7, 13, 87, 105, 110, 100, 32, 100, 105, 114, 101, 99, 116, 105, 111, 110, 0, 229, 72, 19, 0, 10, 27, 3, 6, 68, 97, 116, 101, 0, 1, 77, 101, 97, 115, 117, 114, 109, 101, 110, 116, 32, 116, 105, 109, 101, 46, 0, 4, 64, 0, 4, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 4, 72, 0, 160, 0, 0, 0, 0, 2, 0, 0, 0, 51, 147, 136, 67, 0, 0, 0, 0, 0, 0, 128, 63, 0, 59, 223, 48, 233, 254, 136, 67, 164, 106, 87, 63, 64, 81, 10, 63, 1, 59, 223, 48, 151, 7, 137, 67, 183, 199, 104, 63, 51, 17, 213, 190, 2, 59, 223, 48, 67, 165, 136, 67, 195, 129, 16, 62, 38, 112, 125, 191, 3, 59, 223, 48, 84, 50, 136, 67, 207, 189, 65, 191, 48, 85, 39, 191, 4, 59, 223, 48, 117, 24, 136, 67, 16, 124, 117, 191, 44, 60, 145, 62, 5, 59, 223, 48, 111, 111, 136, 67, 140, 15, 143, 190, 184, 205, 117, 63, 6, 59, 223, 48, 75, 231, 136, 67, 70, 48, 40, 63, 189, 255, 64, 63, 7, 59, 223, 48, 214, 17, 137, 67, 149, 70, 125, 63, 246, 253, 20, 190, 8, 59, 223, 48, 243, 199, 136, 67, 50, 1, 211, 62, 213, 63, 105, 191, 9, 59, 223, 48};
	MarshalHandleHeader stack_handle;

	marshal_handle_create_static(&stack_handle, array, 375, MARSHAL_VL_NONE);

	marshal_print(&stack_handle, NULL, FALSE);

}
i += 0;


















// Validation
i += 0;





















/*
* 
Pre validation Validated: 
 - Section position (structs, unions, enums(orderd/unorderd), allocations)
 - out of bounds
 - struct null termination

Runtime validation:
 - types existing
 - pointers existing / type
 - data string null-termination.

We dont veryfy any allocations.

MARSHAL_VL_NONE
MARSHAL_VL_VERIFY
MARSHAL_VL_VERIFY_SILENT

*/
i += 0;


















// undefined behaviour. non requirements.
// pointers can be invalid.

i = (i * 2) / 2;

i += 0;































{
	MarshalStructMember members[3];
	MarshalTypeID my_weather_type;
	MarshalAllocationID allocation_id;
	float vector[2];
	uint i;


	members[0].type = MARSHAL_TYPE_REAL32;
	members[0].unit = marshal_units_member_text_to_unit("K");
	members[0].vector = 1;
	members[0].name = "temperature";
	members[0].comment = "Ouside temperature.";
	members[0].has_default = FALSE;
	members[0].has_range = FALSE;

	members[1].type = MARSHAL_TYPE_REAL32;
	members[1].unit = marshal_units_member_text_to_unit("m/s");
	members[1].vector = 2;
	members[1].name = "Wind_direction";
	members[1].comment = NULL;
	members[1].has_default = FALSE;
	members[1].has_range = FALSE;

	members[2].type = MARSHAL_TYPE_UINT32;
	members[2].unit = MARSHAL_MEMBER_UNIT_DATE;
	members[2].vector = 1;
	members[2].name = "Date";
	members[2].comment = "Measurment time.";
	members[2].has_default = FALSE;
	members[2].has_range = FALSE;

	h = marshal_handle_create_root(1024, "root", 0, "My weather demo");

	my_weather_type = marshal_struct_allocate(h, "Weather", "List of weater measurents over time", 0, 3, members);
	marshal_allocation_allocate(h, 10, my_weather_type, &allocation_id, NULL, 0, TRUE);

	marshal_pointer_root_set_create(h, "Measurments", allocation_id);

	for(i = 0; i < 10; i++)
	{
		marshal_real32_index_set(h, allocation_id, i, "temperature", 273.15 + sinf((float)i));
		vector[0] = sinf((float)i);
		vector[1] = cosf((float)i);
		marshal_real32_index_vector_set(h, allocation_id, i, "Wind direction", vector, 2);
		marshal_uint64_index_set(h, allocation_id, i, "Date", 26 * 365 * 24 * 60 * 60 + i);
	}

	marshal_print(h, NULL, FALSE);



	marshal_real32_index_set_create_detailed(h, allocation_id, 5, "Rain", 0.02, marshal_units_member_text_to_unit("m"), "How much rain have we had", NULL, NULL);

	marshal_print(h, NULL, FALSE);

	i += 0;


	marshal_struct_member_redefine(h, my_weather_type, ~0, "Date",
		MARSHAL_TYPE_UINT64,
		MARSHAL_MEMBER_UNIT_DATE,
		1,
		"Time",
		NULL,
		NULL,
		NULL);

	marshal_print(h, NULL, FALSE);

	marshal_handle_free(h);

	printf("\n\n\n\n------------------------------\n\n\n\n");

// small code != fast code
}
i += 0;























	printf("\n\n\n\n------------------------------\n\n\n\n");

	h = marshal_handle_create_root(1024, "root", 0, "My demo");
	marshal_int32_root_set_create(h, "My_value", 42);

	printf("My value = %lli\n", marshal_int64_root_get(h, "My_value", 0, &optional_error_code));
	printf("My value = %f\n", marshal_real64_root_get(h, "My_value", 0, &optional_error_code));

	marshal_handle_free(h);
i += 0;






























// member redefine. separate -> leands in to complexity.
i += 0;




















	printf("\n\n\n\n------------------------------\n\n\n\n");

	{
		char *enum_names[4] = {"Cold", "Cool", "Hot", "Unbearable"};
		uint16 values[4] = {263, 272, 297, 308};
		MarshalTypeID my_weather_type, value_type;



		h = marshal_handle_create_root(1024, "root", 0, "My enum demo");

		my_weather_type = marshal_enum_allocate(h, "Some like it", 4, enum_names, values, MARSHAL_TYPE_UINT16);

		{
			char *output_name, *output_enum_names[256];
			MarshalEnumValueBuffer output_values;
	//		marshal_enum_get(h, my_weather_type, &output_name, output_enum_names, &value_type, &output_values);
		}


		marshal_print(h, NULL, FALSE);
	}
	i += 0;





















	printf("\n\n\n\n------------------------------\n\n\n\n");

	{

		struct{
			int hello;
			char world[32];
		}my_memory;

		my_memory.hello = 7274;
		sprintf(my_memory.world, "PROTOCOL 3: Protect the pilot");
		i += 0;

		h = marshal_transform_memory_to_marshal("struct{"
												"	int hello;"
												"	char world[32];"
												"}root;", &my_memory);

		if(h != NULL)
			marshal_print(h, NULL, FALSE);
		i += 0;
	}





















	printf("\n\n\n\n------------------------------\n\n\n\n");
	{

		struct MyLink{
			int32 value;
			struct MyLink *next;
		};

		struct MyLink links[4];
		for(i = 0; i < 4; i++)
		{
			links[i].value = i;
			links[i].next = &links[i + 1];
		}
		links[3].next = NULL;

		i += 0;


		h = marshal_transform_memory_to_marshal("struct root{"
			"	int32 value;"
			"	root *next;"
			"};", links);

		if(h != NULL)
			marshal_print(h, NULL, FALSE);

		i += 0;


		struct SomeLink{
			int64 value;
			struct SomeLink *next;
		};

		struct SomeLink root;

		marshal_transform_marshal_to_memory(h, "struct root{"
			"	int64 value;"
			"	root *next;"
			"};", &root);
		i += 0;

	}
























	printf("\n\n\n\n------------------------------\n\n\n\n");

	{

		struct MyLink{
			int32 value;
			struct MyLink *next;
		};

		struct MyLink links[4];
		for(i = 0; i < 4; i++)
		{
			links[i].value = i;
			links[i].next = &links[i + 1];
		}
		links[3].next = NULL;

		i += 0;


		h = marshal_transform_memory_to_marshal("struct root{"
												"	int32 value;"
												"	root *next;"
												"};", links);

		if(h != NULL)
			marshal_print(h, NULL, FALSE);

		i += 0;


		struct SomeLink{
			int64 value;
			struct SomeLink *next;
		};

		struct SomeLink root;

		marshal_transform_marshal_to_memory(h, "struct root{"
												"	int64 value;"
												"	root *next;"
												"};", &root);
		i += 0;
	}























	printf("\n\n\n\n------------------------------\n\n\n\n");
	{
		struct{
			int *pointer;
			int length;
		}my_vector;

		int array[3] = {2501, 2600, 1337};

		my_vector.pointer = array;
		my_vector.length = 3;

		h = marshal_transform_memory_to_marshal("struct {"
										"int *[length]pointer;"
										"int length;"
										"}root;", &my_vector);

		marshal_print(h, NULL, FALSE);

		struct{
			uint64 array_size;
			float *array;
		}my_other_vector;

		marshal_transform_marshal_to_memory(h,
			"struct {"
			"uint64 count;"
			"float *[count]pointer;"
			"}root;", &my_other_vector);

		i += 0;










		struct{
			uint64 array_size;
			union{
				float *arrayf;
				int *arrayi;
			}array;
			enum{
				FLOAT_ARRAY = 0,
				INT_ARRAY = 1,
			}type;
		}my_union_vector;

		marshal_transform_marshal_to_memory(h,
			"struct {"
			"uint64 count;"
			"union{"
			"	float *[count]arrayf : 0;"
			"	int *[count]arrayf : 1;"
			"}pointer : type;"
			"int type;", &my_union_vector);

		i += 0;
	}










	printf("\n\n\n\n------------------------------\n\n\n\n");
	{
		struct{
			float fahrenheit;
			float inches;
		}my_measurements;

		my_measurements.fahrenheit = 24;
		my_measurements.inches = 12;

		h = marshal_transform_memory_to_marshal("struct {"
			"	float temperature = (x + 459.67) / 1.8 #k;"
			"	float distance = x * 0.0254 #m; "
			"}root;", &my_measurements);

		marshal_print(h, NULL, FALSE);

		struct{
			double celcius;
			double beardsecond;
		}my_other_measurements;

		marshal_transform_marshal_to_memory(h,
			"struct {"
			"	double temperature = x + 273.15 #k;"
			"	double distance = x * 0.000000005 #m; "
			"}root;", &my_other_measurements);

		i += 0;
	}


	printf("\n\n\n\n------------------------------\n\n\n\n");


















	/*
		from = marshal_parser_from_c_code(from, 0, TRUE);
		to = marshal_parser_from_c_code(to, 0, FALSE);
		cache = marshal_transform_create(from, to, TRUE, FALSE);
		marshal_transform(cache, from, to, (uint8 *)&read_memory, NULL);
	*/
	i += 0;





















	//	          Marshal
	//	Sourse ->         -> instructions -> execution;
	//			  Layout 
	i += 0;





















	// show code
i += 0;


















{
		struct{
			size_t length;
			char *text;
		}String;
}
i += 0;














{
		struct{
			size_t length;
			char text[1];
		}String;
}
i += 0;



























{
		struct{
			uint32 length;
			char text[1];
		}String;
}
i += 0;


















{
		struct{
			uint32 length;
			uint32 alllocated;
			char text[1];
		}String;
}
i += 0;














{
		struct{
			int token_type;
			char *pointer_to_source; // "Token terminated string"
		}Token;
}
i += 0;












	// dont prescribe implementation:
	// pre prosession. 
	i += 0;

















	uint8 array[375] = {16, 64, 0, 0, 45, 0, 0, 20, 114, 111, 111, 116, 0, 77, 121, 32, 119, 101, 97, 116, 104, 101, 114, 32, 100, 101, 109, 111, 0, 0, 16, 3, 72, 77, 101, 97, 115, 117, 114, 109, 101, 110, 116, 115, 0, 16, 72, 0, 0, 142, 0, 0, 43, 87, 101, 97, 116, 104, 101, 114, 0, 76, 105, 115, 116, 32, 111, 102, 32, 119, 101, 97, 116, 101, 114, 32, 109, 101, 97, 115, 117, 114, 101, 110, 116, 115, 32, 111, 118, 101, 114, 32, 116, 105, 109, 101, 0, 14, 40, 3, 13, 116, 101, 109, 112, 101, 114, 97, 116, 117, 114, 101, 0, 36, 89, 19, 0, 79, 117, 115, 105, 100, 101, 32, 116, 101, 109, 112, 101, 114, 97, 116, 117, 114, 101, 46, 0, 6, 23, 7, 13, 87, 105, 110, 100, 32, 100, 105, 114, 101, 99, 116, 105, 111, 110, 0, 229, 72, 19, 0, 10, 27, 3, 6, 68, 97, 116, 101, 0, 1, 77, 101, 97, 115, 117, 114, 109, 101, 110, 116, 32, 116, 105, 109, 101, 46, 0, 4, 64, 0, 4, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 4, 72, 0, 160, 0, 0, 0, 0, 2, 0, 0, 0, 51, 147, 136, 67, 0, 0, 0, 0, 0, 0, 128, 63, 0, 59, 223, 48, 233, 254, 136, 67, 164, 106, 87, 63, 64, 81, 10, 63, 1, 59, 223, 48, 151, 7, 137, 67, 183, 199, 104, 63, 51, 17, 213, 190, 2, 59, 223, 48, 67, 165, 136, 67, 195, 129, 16, 62, 38, 112, 125, 191, 3, 59, 223, 48, 84, 50, 136, 67, 207, 189, 65, 191, 48, 85, 39, 191, 4, 59, 223, 48, 117, 24, 136, 67, 16, 124, 117, 191, 44, 60, 145, 62, 5, 59, 223, 48, 111, 111, 136, 67, 140, 15, 143, 190, 184, 205, 117, 63, 6, 59, 223, 48, 75, 231, 136, 67, 70, 48, 40, 63, 189, 255, 64, 63, 7, 59, 223, 48, 214, 17, 137, 67, 149, 70, 125, 63, 246, 253, 20, 190, 8, 59, 223, 48, 243, 199, 136, 67, 50, 1, 211, 62, 213, 63, 105, 191, 9, 59, 223, 48};
	MarshalHandleHeader stack_handle;
	marshal_handle_create_static(&stack_handle, array, 375, MARSHAL_VL_VERIFY);
	marshal_print(&stack_handle, NULL, FALSE);


	marshal_micro_gen(&stack_handle, "marshal_test_micro_marshal.c", "marshal_test_micro_marshal.h", "marshal_test_micro", TRUE, TRUE, TRUE);

	marshal_test_demo_micro();

	// Multiple implementations
	i += 0;




















	// Demo 4
	i += 0;





















	{
		struct{
			struct{
				uint8 red;
				uint8 green;
				uint8 blue;
			}*pixels;
			uint x_size;
			uint y_size;
		}image;

		image.pixels = NULL;
		char *source =
			"struct{\n"
			"	uint8 red #RedRGBS;\n"
			"	uint8 green #GreenRGBS;\n"
			"	uint8 blue #BlueRGBS;\n"
			"}pixel;\n"
			"struct image{\n"
			"	pixel *[x_size][y_size]Pixels #Image;\n"
			"	uint x_size;\n"
			"	uint y_size;\n"
			"};\n";

		h = marshal_parser_from_c_code(source, 0, TRUE);

	}
	i += 0;








	// The internat is in trouble.
	i += 0;

















	// Storage is cheep. Yes really.
	i += 0;



















	// 12 Terra = 500 Euro/USD
	// All of english wikipendia 5$ 
	i += 0;

















	//  Step one: Marshal Store data.
	i += 0;






















	//  Step two: Store many peaces of data.
	i += 0;




















	//  Step three: Syncronize data.
	i += 0;


















	//  Step four: Syncronize the world.
	i += 0;


















	// Im building this for me.
	i += 0;


















	// If you want to contribute get in touch!
	i += 0;














	// Integrate ranges
	// Hammer on veryify
	// More parser feature
	// Remve root header
	// make print and parser compatible 
	i += 0;

















	// I will do this.
	// It will succeed for me.
	i += 0;

















	// I am an optimist
	i += 0;













	// I think there is a 10% chance it will sucseed for others.
	i += 0;













	//	unravel.org
	i += 0;















}

