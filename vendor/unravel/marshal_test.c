
#include <string.h>
#include "forge.h"
#include "imagine.h"
#include "marshal.h"

void marshal_test_handle_write_content(uint8 *data, uint32 size)
{
	uint i;
	size -= sizeof(uint32);
	memcpy(data, &size, sizeof(uint32));
	data += sizeof(uint32);
	for(i = 0; i < size; i++)
		data[i] = i;
}

boolean marshal_test_handle_verify(uint8 *data, uint32 size)
{
	uint32 block_size;
	uint i;
	while(size != 0)
	{
		if(size < sizeof(uint32))
		{
			printf("Marshal ERROR: Not enough memmory to store header\n");
			return FALSE;
		}
		memcpy(&block_size, data, sizeof(uint32));
		data += sizeof(uint32);
		size -= sizeof(uint32);
		if(size < block_size)
		{
			printf("Marshal ERROR: Not enough memmory to store header\n");
			return FALSE;
		}
		for(i = 0; i < block_size; i++)
		{
			if(data[i] != (uint8)i)
			{
				printf("Marshal ERROR: Not enough memmory to store header\n");
				return FALSE;
			}
		}
		data += block_size;
		size -= block_size;
	}
	return TRUE;
}

MarshalParseFuncOutput marshal_handle_parse_erase_all_test(uint8 *data, size_t *add, void *user)
{
	uint32 size, *seed;
	memcpy(&size, data, sizeof(uint32));
	*add = size + sizeof(uint32);
	seed = user;
	if(marshal_code_gen_randi((*seed)++) % 4 == 0)
		return marshal_code_gen_randi((*seed)++) % 4;
	return MARSHAL_P_NONE;
}

MarshalParseFuncOutput marshal_handle_parse_shrink_all_test(uint8 *data, size_t *add, size_t *new_size, void *user)
{
	uint32 size, *seed;
	memcpy(&size, data, sizeof(uint32));
	*add = size + sizeof(uint32);
	seed = user;
	if(marshal_code_gen_randi((*seed)++) % 4 == 0 && size != 0)
	{
		*new_size = (marshal_code_gen_randi((*seed)++) % size) + sizeof(uint32);
		return marshal_code_gen_randi((*seed)++) % 4;
	}
	return MARSHAL_P_NONE;
}

MarshalParseFuncOutput marshal_handle_parse_grow_all_test_func(uint8 *data, size_t *add, size_t *new_size, void *user)
{
	uint32 size, *seed;
	memcpy(&size, data, sizeof(uint32));
	*add = size + sizeof(uint32);
	seed = user;
	if(marshal_code_gen_randi((*seed)++) % 4 == 0 && size != 0)
	{
		*new_size = seed[1] = size + (marshal_code_gen_randi((*seed)++) % size) + sizeof(uint32);
		return marshal_code_gen_randi((*seed)++) % 4;
	}
	return MARSHAL_P_NONE;
}

void marshal_handle_parse_grow_all_write_func(uint8 *old_data, uint8 *new_data, void *user)
{
	marshal_test_handle_write_content(new_data, ((uint32 *)user)[1]);
}


void marshal_test_handle()
{
	MarshalHandleHeader *h;
	uint i, j, object_count, section_id = 0;
	size_t size, allocated = 1024;
	uint32 seed[2] = {0};
	uint8 *data, *buffer = NULL;
	buffer = malloc(allocated);
	for(i = 0; i < 100; i++)
	{
		object_count = 1;
		h = marshal_handle_create_empty(100 * i * i);
		data = marshal_handle_add_to_end(h, section_id, 12, 24);
		marshal_test_handle_write_content(data, 12);
		for(j = 0; j < 1000; j++)
		{
			if(j == 475)
				j += 0;
			switch(marshal_code_gen_randi(seed[0]++) % 5)
			{
				case 0 :
					data = marshal_handle_add_to_end(h, section_id, 12, 24);
					marshal_test_handle_write_content(data, 12);
				break;
				case 1 :
					marshal_handle_parse_erase_all(h, section_id, marshal_handle_parse_erase_all_test, seed);
				break;
				case 2 :
					marshal_handle_parse_shrink_all(h, section_id, marshal_handle_parse_shrink_all_test, seed);
				break;
				case 3 :
					marshal_handle_parse_grow_all(h, section_id, marshal_handle_parse_grow_all_test_func,
																 marshal_handle_parse_grow_all_write_func, seed);
			}
			size = marshal_handle_write_buffer_size(h);
			f_debug_mem_check_bounds(); 
			if(allocated < size)
			{
				free(buffer);
				allocated = size + 1024;
				buffer = malloc(allocated);
			}
			f_debug_mem_check_bounds(); 
			marshal_handle_write_buffer(h, buffer); 
			f_debug_mem_check_bounds();
			if(!marshal_test_handle_verify(buffer, size))
			{
				free(buffer);
				return;
			}
		}
		f_debug_mem_print(0);
		marshal_handle_free(h); 
	}
	f_debug_mem_print(0);
	free(buffer);
}

extern void marshal_buffer_print(MarshalHandleHeader *h);


void marshal_code_gen_access();
void marshal_test2();
void marshal_struct_member_test();
void marshal_pack_enum_orderd_test();
void marshal_pack_enum_test();



void marshal_print(MarshalHandleHeader *h, FILE *output, boolean strict_c_only);
void marshal_code_gen_access();

/*
Everything is an array of key/value stores.
A value can be a pointer to another key/value store array.

*/





void marshal_test_fast()
{
	MarshalHandleHeader *h;
	uint32 pointer_id;
	int8 test;
	h = marshal_handle_create_root(50000, "Hello world", 0, "This is my root data structure");

//	marshal_int8_root_set_create(h, "MyValue", 64);
//	test = marshal_int16_root_get_create(h, "MyValue", 47, NULL);
	
	marshal_print(h, NULL, FALSE);
	
	marshal_member_access_pointer(h, "Pointer", MARSHAL_ALLOCATION_ROOT_ID, 0, MARSHAL_TYPE_REAL32, &pointer_id, TRUE, NULL);

	marshal_print(h, NULL, FALSE);
	h += 0;
}

void marshal_parser_test();


void marshal_generated_test_save(void)
{
	/* test for test_id 8801 frommemory tomarshal */

	{
		MarshalHandleHeader *from;
		MarshalHandleHeader *to;
		char *from_struct =
			"enum{\n"
			"	BRAVO = 9,\n"
			"	CHARLY = 14,\n"
			"	DELTA = 19,\n"
			"	ECHO = 24,\n"
			"	FOXTROT = 29,\n"
			"	GOLF = 34,\n"
			"	HOTEL = 39,\n"
			"	ALPHA = 44\n"
			"}EnumUnOrderedalpha;\n"
			"enum{\n"
			"	DELTA = 19,\n"
			"	ECHO = 24,\n"
			"	FOXTROT = 29,\n"
			"	GOLF = 34,\n"
			"	HOTEL = 39,\n"
			"	ALPHA = 44,\n"
			"	BRAVO = 49,\n"
			"	CHARLY = 54\n"
			"}EnumUnOrderedbravo;\n"
			"struct{\n"
			"	uint16 juliet;\n"
			"	uint32 papa[2];\n"
			"}MyCompound;\n"
			"struct{\n"
			"	MyCompound struct_to_struct;\n"
			"	MyCompound *struct_pointer_to_struct;\n"
			"	MyCompound struct_to_struct_pointer;\n"
			"	MyCompound *struct_pointer_to_struct_pointer;\n"
			"	int32 integer  = (x * 3) + 3;\n"
			"	int32 integer2  = (x * 3.3) + 3.2;\n"
			"	real32 real  = (x * 3) + 3;\n"
			/*	"	float value_to_value;\n"
				"	float value_to_value_convert;\n"
				"	float value_to_pointer;\n"
				"	float *pointer_to_pointer;\n"
				"	float array_to_pointer[16];\n"
				"	float *[pointer_to_array_length * 4 + 2]pointer_to_array;\n"
				"	uint32 pointer_to_array_length;\n"
				"	float array_to_array[15];\n"*/
			"}root;\n";
		;
		char *to_struct =
			"enum{\n"
			"	DELTA,\n"
			"	ECHO,\n"
			"	FOXTROT,\n"
			"	GOLF,\n"
			"	HOTEL,\n"
			"	ALPHA,\n"
			"	BRAVO,\n"
			"	CHARLY\n"
			"}EnumOrderedalpha;\n"
			"enum{\n"
			"	BRAVO = 17,\n"
			"	CHARLY = 20,\n"
			"	DELTA = 23,\n"
			"	ECHO = 26,\n"
			"	FOXTROT = 29,\n"
			"	GOLF = 32,\n"
			"	HOTEL = 35,\n"
			"	ALPHA = 38\n"
			"}EnumUnOrderedalpha;\n"
			"struct{\n"
			"	uint16 juliet;\n"
			"	uint32 papa[2];\n"
			"}MyCompound;\n"
			"struct{\n"
			"	MyCompound struct_to_struct;\n"
			"	MyCompound struct_pointer_to_struct;\n"
			"	MyCompound *struct_to_struct_pointer;\n"
			"	MyCompound *struct_pointer_to_struct_pointer;\n"
			"	int32 integer  = (x * 3) + 3;\n"
			"	int32 integer2  = (x * 3.3) + 3.2;\n"
			"	real32 real  = (x * 3) + 3;\n"
			/*	"	float value_to_value;\n"
				"	double value_to_value_convert;\n"
				"	float *[value_to_pointer_length]value_to_pointer;\n"
				"	uint32 value_to_pointer_length;\n"
				"	float *pointer_to_pointer;\n"
				"	float *[array_to_pointer_length]array_to_pointer;\n"
				"	uint16 array_to_pointer_length;\n"
				"	float pointer_to_array[12];\n"
				"	float array_to_array[12];\n"*/
			"}root;\n";
		;

		typedef struct{
			uint16 juliet;
			uint32 papa[2];
		}MyCompoundX;
		struct{
			MyCompoundX struct_to_struct;
			MyCompoundX *struct_pointer_to_struct;
			MyCompoundX struct_to_struct_pointer;
			MyCompoundX *struct_pointer_to_struct_pointer;
			int32 integer;
			int32 integer2;
			float real;
			float value_to_value;
			float value_to_value_convert;
			float value_to_pointer;
			float *pointer_to_pointer;
			float array_to_pointer[16];
			float *pointer_to_array;
			uint32 pointer_to_array_length;
			float array_to_array[15];
		}read_memory;
		struct{
			MyCompoundX struct_to_struct;
			MyCompoundX struct_pointer_to_struct;
			MyCompoundX *struct_to_struct_pointer;
			MyCompoundX *struct_pointer_to_struct_pointer;
			int32 integer;
			int32 integer2;
			float real;
			float value_to_value;
			double value_to_value_convert;
			float *value_to_pointer;
			uint32 value_to_pointer_length;
			float *pointer_to_pointer;
			float *array_to_pointer;
			uint16 array_to_pointer_length;
			float pointer_to_array[12];
			float array_to_array[12];
		}write_memory;
		int papa_buffer[1] = {19};
		MyCompoundX compound_buffer[1];
		MarshalAllocationID allocation_id;
		MarshalInstructionCache *cache;
		MarshalAccessReturnCode return_code;
		float array_buffer[14] = {66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79};
		char *string, *string2, string_buffer[64];
		uint i;

		/* set up marshal data structures */

		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		to = marshal_parser_from_c_code(to_struct, 0, TRUE);
		cache = marshal_transform_create(from, to, TRUE, TRUE);

		if(cache != NULL)
		{
			/* initialize data */

			compound_buffer[0].juliet = 1337;
			compound_buffer[0].papa[0] = 7274;
			compound_buffer[0].papa[1] = 1138;

			read_memory.value_to_value = 11;
			read_memory.value_to_value_convert = 22;
			read_memory.value_to_pointer = 33;
			read_memory.pointer_to_pointer = NULL;
			for(i = 0; i < 16; i++)
				read_memory.array_to_pointer[i] = 44 + i;
			read_memory.pointer_to_array = array_buffer;
			read_memory.pointer_to_array_length = 3;
			for(i = 0; i < 15; i++)
				read_memory.array_to_array[i] = 55 + i;

			memcpy(&read_memory.struct_to_struct, compound_buffer, sizeof(MyCompoundX));
			read_memory.struct_pointer_to_struct = compound_buffer;
			memcpy(&read_memory.struct_to_struct_pointer, compound_buffer, sizeof(MyCompoundX));
			read_memory.struct_pointer_to_struct_pointer = compound_buffer;

			read_memory.integer = 3;
			read_memory.integer2 = 3;
			read_memory.real = 3;


			/* transform the memory */

			memset(&write_memory, 0, sizeof(write_memory));
			marshal_transform(cache, from, to, (uint8 *)&read_memory, (uint8 *)&write_memory);

			/* test */


			/* cleanup */

			marshal_transform_destroy(cache);
		}
		marshal_handle_free(from);
		marshal_handle_free(to);
	}
}



void marshal_generated_test_expression(void)
{
	/* test for test_id 8801 frommemory tomarshal */

	{
		MarshalHandleHeader *from;
		MarshalHandleHeader *to;
		char *from_struct =
			"struct{\n"
			"	int32 int_int_to_int_int  = (x * 5) + 8;\n"
			"	int32 int_real_to_int_real  = (x * 3.3) + 3.2;\n"
			"	real32 real_real_to_real_real  = (x * 3) + 3;\n"
			"}root;\n";

		char *to_struct =
			"struct{\n"
			"	int32 int_int_to_int_int  = (x * 3) + 3;\n"
			"	int32 int_real_to_int_real  = (x * 3.3) + 3.2;\n"
			"	real32 real_real_to_real_real  = (x * 3) + 3;\n"
			"}root;\n";
		;

		struct{
			int32 int_int_to_int_int;
			int32 int_real_to_int_real;
			float real_real_to_real_real;
		}read_memory;

		struct{
			int32 int_int_to_int_int;
			int32 int_real_to_int_real;
			float real_real_to_real_real;
		}write_memory;

		MarshalAllocationID allocation_id;
		MarshalInstructionCache *cache;
		MarshalAccessReturnCode return_code;
		uint i;

		/* set up marshal data structures */

		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		to = marshal_parser_from_c_code(to_struct, 0, TRUE);
		cache = marshal_transform_create(from, to, TRUE, TRUE);

		if(cache != NULL)
		{
			/* initialize data */

			read_memory.int_int_to_int_int = 3;
			read_memory.int_real_to_int_real = 3;
			read_memory.real_real_to_real_real = 3;
			/* transform the memory */
			memset(&write_memory, 0, sizeof(write_memory));
			marshal_transform(cache, from, to, (uint8 *)&read_memory, (uint8 *)&write_memory);

			marshal_transform_destroy(cache);
		}
		marshal_handle_free(from);
		marshal_handle_free(to);
	}
}


void marshal_generated_test_unions(void)
{
	/* test for test_id 8801 frommemory tomarshal */

	{
		void *cache;
		uint i = 0;
		MarshalHandleHeader *from;
		MarshalHandleHeader *to;
		MarshalAllocationID allocation_id;

		char *from_struct =

			"struct{\n"
		//	"	int32 identifyer;\n"
			"	float real = 42;\n"
			"}StructB;\n"
			"struct{\n"
			"	StructB MyUnion;\n"
			"}root;\n";


		char *to_struct =
			"struct{\n"
			"	int32 identifyer = 1138;\n"
			"	int32 integer;\n"
			"}StructA;\n"
			"struct StructB{\n"
			"	int32 identifyer = 7274;\n"
			"	float real;\n"
			"};\n"
			"struct{\n"
			"	union{\n"
			"		StructA *a : 1138;"
			"		StructB *b : 7274;"
			"	}MyUnion : type; \n"
			"	int32 type;\n"
			"}root;\n";


		typedef struct{
			int32 identifyer;
			int32 integer;
		}StructA;
		typedef struct{
			int32 identifyer;
			float real;
		}StructB;
		struct{
			union{
				StructA *a;
				StructB *b;
			}MyUnion;
			int32 type;
		}root;


		to = marshal_parser_from_c_code(to_struct, 0, TRUE);
		from = marshal_parser_from_c_code(from_struct, 0, FALSE);

	//	marshal_uint32_root_set(from, "MyUnion", 42);
		printf("----------------------- from -------------------------\n");
		marshal_print(from, NULL, FALSE);
		printf("-----------------------  to  -------------------------\n");
		marshal_print(to, NULL, FALSE);

		cache = marshal_transform_create(from, to, TRUE, FALSE);

		if(cache != NULL)
		{
			marshal_allocation_allocate(from, 1, 64 + 8, &allocation_id, NULL, 0, FALSE);
			marshal_real32_set(from, allocation_id, "real", 42);
			marshal_pointer_root_set(from, "MyUnion", allocation_id);
			marshal_print(from, NULL, FALSE);

			marshal_transform(cache, from, to, NULL, (uint8 *)&root);
		//	marshal_print(to, NULL, FALSE);
			i += 0;
		}




		from_struct =
			"struct{\n"
			"	union {\n"
			"		int32 *[length]a : 0;"
			"		char *[length]b : 1;"
			"	}structs : identifyer;\n"
			"	uint32 identifyer; \n"
			"	uint32 length; \n"
			"}root;\n";
		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		marshal_print(from, NULL, FALSE);
		marshal_handle_free(from);


		from_struct =
			"struct{\n"
			"	int32 identifyer;\n"
			"	int32 integer;\n"
			"}StructA;\n"
			"struct{\n"
			"	int32 identifyer;\n"
			"	float real;\n"
			"}StructB;\n"
			"struct{\n"
			"	union{\n"
			"   StructA a : 0;\n"
			"   StructB b :	1;\n"
			"	}structs;\n"
			"}root;\n";
		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		marshal_handle_free(from);

		from_struct =
			"struct{\n"
			"	int32 identifyer;\n"
			"	int32 integer;\n"
			"}StructA;\n"
			"struct{\n"
			"	int32 identifyer;\n"
			"	float real;\n"
			"}StructB;\n"
			"struct{\n"
			"	union{\n"
			"		StructA *a : 0;"
			"		StructA *b : 1;"
			"	}structs;\n"
			"}root;\n";
		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		marshal_handle_free(from);


		from_struct =
			"struct{\n"
			"	union{\n"
			"		int32 a : 0;"
			"		float b : 1;"
			"	}structs : identifyer;\n"
			"	uint32 identifyer;\n"
			"}root;\n";
		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		marshal_handle_free(from);




		from_struct =
			"struct{\n"
			"	union{\n"
			"		struct{\n"
			"			int32 *[length]a;\n"
			"		}a: 0;\n"
			"		struct{\n"
			"			float *[length]a;\n"
			"		}b: 1;\n"
			"	}structs : identifyer;\n"
			"	uint32 identifyer; \n"
			"	uint32 length; \n"
			"}root;\n";
		from = marshal_parser_from_c_code(from_struct, 0, TRUE);
		marshal_handle_free(from);
	}
}
/*
typedef struct{
	float temperature;
	float Wind_direction[2];
	uint32 Date;
}Weather;

typedef struct{
	Weather *Measurments;
	unsigned int Measurments_length;
	char *string;
}root;

extern void marshal_test_micro_pack(root *p, unsigned char *buffer);
extern size_t marshal_test_micro_pack_size(root *p);
extern root *marshal_test_micro_unpack(unsigned char *data, size_t data_length, unsigned char *aligned_memory);
extern size_t marshal_test_micro_unpack_size(unsigned char *data, size_t data_length);


void marshal_test_micro()
{
	MarshalHandleHeader stack_handle;
	size_t size, unpack_size;
	root r, *root;
	Weather w[3];
	uint8 *buffer;
	w[0].temperature = 22;
	w[0].Wind_direction[0] = 2.0;
	w[0].Wind_direction[1] = 2.0;
	w[0].Date = 5000;
	w[1].temperature = 23;
	w[1].Wind_direction[0] = 1.0;
	w[1].Wind_direction[1] = -2.0;
	w[1].Date = 10000;
	w[2].temperature = 24;
	w[2].Wind_direction[0] = -1.0;
	w[2].Wind_direction[1] = 3.0;
	w[2].Date = 20000;
	r.Measurments = w;
	r.Measurments_length = 3;
	r.string = "Oh my god thats some funky shit";
	size = marshal_test_micro_pack_size(&r);
	buffer = malloc(size);
	marshal_test_micro_pack(&r, buffer);
	marshal_handle_create_static(&stack_handle, buffer, size, MARSHAL_VL_VERIFY);
	marshal_print(&stack_handle, NULL, FALSE);
	unpack_size = marshal_test_micro_unpack_size(buffer, size);
	root = malloc(unpack_size);
	root = marshal_test_micro_unpack(buffer, size, root);
	size += 0;
}
*/


void marshal_test()
{
	MarshalStructMember members[8], member_output;
	MarshalHandleHeader *h, *h2, stack_handle;
	uint64 value = 0xE0E0E0E0E0E0E0E0, progress;
	float float_default = PI;
	double read_value;
	char  *enum_names[4] = {"Hey", "Boy", "Hey", "Girl"}, *output_name, charcter_buffer[64];
	int64 enum_values[4] = {1138, 7274, 42, 2600};
//	MarshalStruct struct_output;
//	int64 enum_values[4] = {0x5555, 0xAAAA, 0xBBBB, 0xCCCC};
	uint8 value8 = 0x01, *serialized, *p;
	MarshalAllocationID allocation_id[2], id;	
	MarshalTypeID type;
	uint32 default_pointer = 1;
	uint16 bound;
	size_t size, offset;
	uint i = 0, enum_id;
	

	marshal_code_gen_access();
	return;
	marshal_parser_test();
	marshal_test_fast();

	h = marshal_handle_create_empty(1024 * 1024);

	members[0].type = MARSHAL_TYPE_UINT32;
	members[0].unit = 0;
	members[0].vector = 1;
	members[0].name = "Integer";
	members[0].comment = "This is my int";
	memset(&members[0].default_value, 0, 256);
	members[1].type = marshal_enum_allocate(h, "EnumOne", 3, enum_names, NULL, 0);
	members[1].unit = 0;
	members[1].vector = 1;
	members[1].name = "orderd enum";
	members[1].comment = "This is my enum";
	memset(&members[1].default_value, 0, 256);
	members[2].type = marshal_enum_allocate(h, "EnumTwo", 4, enum_names, enum_values, MARSHAL_TYPE_INT64);
	members[2].unit = 0;
	members[2].vector = 1;
	members[2].name = "unorderd enum";
	members[2].comment = "This is my enum";
	memset(&members[2].default_value, 0, 256);
	members[3].type = 64;
	members[3].unit = 0;
	members[3].vector = 1;
	members[3].name = "link";
	members[3].comment = "This is an indirection test";
	memset(&members[3].default_value, 0, 256);
	members[4].type = MARSHAL_TYPE_REAL32;
	members[4].unit = 0;
	members[4].vector = 1;
	members[4].name = "float";
	members[4].comment = "This is my float";
	memset(&members[4].default_value, 0, 256);
	members[5].type = MARSHAL_TYPE_TEXT;
	members[5].unit = 0;
	members[5].vector = 16;
	members[5].name = "textbuffer";
	members[5].comment = "This is a buffer";
	memset(&members[5].default_value, 0, 256);
	members[6].type = MARSHAL_TYPE_TEXT;
	members[6].unit = 0;
	members[6].vector = 1;
	members[6].name = "textpointer";
	members[6].comment = "This is a pointer";
	memset(&members[6].default_value, 0, 256);
	members[7].type = MARSHAL_TYPE_BOUND_UINT32;
	members[7].unit = 0;
	members[7].vector = 1;
	members[7].name = "bound";
	members[7].comment = "This is a bound value";
	memset(&members[7].default_value, 0, 256);

	type = marshal_struct_allocate(h, "MyStruct", "This is my first test Marshal struct", 0, 8, members);

	size = marshal_type_sizeof(h, type);
	marshal_print(h, NULL, FALSE);


	p = marshal_allocation_allocate(h, 1, type, &id, NULL, 0, TRUE);

	marshal_print(h, NULL, FALSE);
	
	for(i = 0; i < 19; i++)
		marshal_struct_member_add(h, MARSHAL_TYPE_REAL32, MARSHAL_TYPE_UINT16,
										0,
										1,
										marshal_type_c_names[i], NULL, NULL, NULL);
	marshal_struct_member_add(h, type, MARSHAL_TYPE_UINT16,
										0,
										1,
										 "target", "This param was added later", NULL, NULL);


	
	size = marshal_type_sizeof(h, type);



	marshal_print(h, NULL, FALSE);

//	marshal_struct_member_redefine(h, type, "float", MARSHAL_TYPE_UINT16, 16, 1, "float", "My int changed", NULL);
	
	marshal_print(h, NULL, FALSE);
	/*
	marshal_struct_member_lookup_by_name(h, type, "link",
													&member_output.type,
													&member_output.indirection,
													&member_output.unit,
													&member_output.vector,																					
													&member_output.comment,
													&member_output.default_value,
													&offset,
													&size);

	memcpy(&h->sections[3].base_pointer[MARSHAL_PACK_ALLOCATION_HEADER_SIZE + offset], &default_pointer, 4);
	*/

	bound = 128 * 256;
	bound = marshal_member_access_number(h, "bound", id, 0, MARSHAL_TYPE_BOUND_UINT16, 1, &bound, TRUE, NULL);

	marshal_member_access_write_text(h, "textpointer", id, 0, "Hello World", FALSE);
	marshal_member_access_write_text(h, "textbuffer", id, 0, "Bye World", FALSE);

	for(i = 0; i < 8; i++)
	{
		printf("%s: ", members[i].name);
		if(MARSHAL_ARC_SUCCESS == marshal_member_access_read_text(h, members[i].name, id,  0, &output_name, charcter_buffer))
			printf("%s\n", output_name);
		else
			printf("Not found\n");
	}
	if(MARSHAL_ARC_SUCCESS == marshal_member_access_read_text(h, "textbuffer", id, 0, &output_name, NULL))
		printf("output text %s\n", output_name);


	f_print_raw(h->sections[3].base_pointer, h->sections[3].size);

	read_value = 9;
	


	read_value = 47;

	if(MARSHAL_ARC_SUCCESS == marshal_member_access_number(h, "link.Something", id, 0, MARSHAL_TYPE_REAL64, 1, &read_value, TRUE, NULL))
		printf("Found wrote %f\n", read_value);

	if(MARSHAL_ARC_SUCCESS == marshal_member_access_number(h, "link.Something", id, 0, MARSHAL_TYPE_REAL64, 1, &read_value, FALSE, NULL))
		printf("Found float as a double %f\n", read_value);

	marshal_print(h, NULL, FALSE);

	if(MARSHAL_ARC_SUCCESS == marshal_member_access_number(h, "unorderd enum", id, 0, MARSHAL_TYPE_REAL64, 1, &read_value, FALSE, NULL))
		printf("Found float as a double %f\n", read_value);

/* {
		uint new_seconds = 0 , new_fractions = 0, old_seconds =0 , old_fractions = 0;
		double time;
		imagine_current_time_get(&old_seconds, &old_fractions);
		for(i = 0; i < 50000000; i++)
			marshal_member_access_number(h, "float", id, 0, MARSHAL_TYPE_REAL32, 1, &read_value, FALSE, NULL);		
		imagine_current_time_get(&new_seconds, &new_fractions);
		time = imagine_delta_time_compute(new_seconds, new_fractions, old_seconds, old_fractions);
		printf("timer = %f (ops per second: %u) early out \n", time, (uint)((double)i / time));
		
		imagine_current_time_get(&old_seconds, &old_fractions);
		for(i = 0; i < 50000000; i++)
			marshal_member_access_number(h, "target", id, 0, MARSHAL_TYPE_REAL32, 1, &read_value, FALSE, NULL);		
		imagine_current_time_get(&new_seconds, &new_fractions);
		time = imagine_delta_time_compute(new_seconds, new_fractions, old_seconds, old_fractions);
		printf("timer = %f (ops per second: %u) late out\n", time, (uint)((double)i / time));
	}*/
	marshal_print(h, NULL, FALSE);
	return;
}




void marshal_test_perfomance()
{
	MarshalStructMember members[8], member_output;
	MarshalHandleHeader* h, * h2, stack_handle;
	uint64 value = 0xE0E0E0E0E0E0E0E0, progress;
	float float_default = PI;
	double read_value;
	char* enum_names[4] = { "Hey", "Boy", "Hey", "Girl" }, * output_name, charcter_buffer[64];
	int64 enum_values[4] = { 1138, 7274, 42, 2600 };
	//	MarshalStruct struct_output;
	//	int64 enum_values[4] = {0x5555, 0xAAAA, 0xBBBB, 0xCCCC};
	uint8 value8 = 0x01, * serialized, * p;
	MarshalAllocationID allocation_id[2], id;
	MarshalTypeID type;
	uint32 default_pointer = 1;
	uint16 bound;
	size_t size, offset;
	uint i = 0, enum_id;


	h = marshal_handle_create_empty(1024 * 1024);

	members[0].type = MARSHAL_TYPE_UINT32;
	members[0].unit = 0;
	members[0].vector = 1;
	members[0].name = "Integer";
	members[0].comment = "This is my int";
	memset(&members[0].default_value, 0, 256);
	members[1].type = marshal_enum_allocate(h, "EnumOne", 3, enum_names, NULL, 0);
	members[1].unit = 0;
	members[1].vector = 1;
	members[1].name = "orderd enum";
	members[1].comment = "This is my enum";
	memset(&members[1].default_value, 0, 256);
	members[2].type = marshal_enum_allocate(h, "EnumTwo", 4, enum_names, enum_values, MARSHAL_TYPE_INT64);
	members[2].unit = 0;
	members[2].vector = 1;
	members[2].name = "unorderd enum";
	members[2].comment = "This is my enum";
	memset(&members[2].default_value, 0, 256);
	members[3].type = 64;
	members[3].unit = 0;
	members[3].vector = 1;
	members[3].name = "link";
	members[3].comment = "This is an indirection test";
	memset(&members[3].default_value, 0, 256);
	members[4].type = MARSHAL_TYPE_REAL32;
	members[4].unit = 0;
	members[4].vector = 1;
	members[4].name = "float";
	members[4].comment = "This is my float";
	memset(&members[4].default_value, 0, 256);
	members[5].type = MARSHAL_TYPE_TEXT;
	members[5].unit = 0;
	members[5].vector = 16;
	members[5].name = "textbuffer";
	members[5].comment = "This is a buffer";
	memset(&members[5].default_value, 0, 256);
	members[6].type = MARSHAL_TYPE_TEXT;
	members[6].unit = 0;
	members[6].vector = 1;
	members[6].name = "textpointer";
	members[6].comment = "This is a pointer";
	memset(&members[6].default_value, 0, 256);
	members[7].type = MARSHAL_TYPE_BOUND_UINT32;
	members[7].unit = 0;
	members[7].vector = 1;
	members[7].name = "bound";
	members[7].comment = "This is a bound value";
	memset(&members[7].default_value, 0, 256);
	for(i = 0; i < 8; i++)
	{
		members[i].has_default = FALSE;
		members[i].has_range = FALSE;
	}

	type = marshal_struct_allocate(h, "MyStruct", "This is my first test Marshal struct", 0, 8, members);

	size = marshal_type_sizeof(h, type);
	marshal_allocation_allocate(h, 1, type, &id, NULL, 0, TRUE);
//	marshal_print(h, NULL, FALSE);


	 {
			uint new_seconds = 0 , new_fractions = 0, old_seconds =0 , old_fractions = 0;
			double time;
			for (i = 0; i < 10000000; i++)
				marshal_member_access_number(h, "float", id, 0, MARSHAL_TYPE_REAL32, 1, &read_value, FALSE, NULL);
			imagine_current_time_get(&old_seconds, &old_fractions);
			for(i = 0; i < 100000000; i++)
				marshal_member_access_number(h, "float", id, 0, MARSHAL_TYPE_REAL32, 1, &read_value, FALSE, NULL);
			imagine_current_time_get(&new_seconds, &new_fractions);
			time = imagine_delta_time_compute(new_seconds, new_fractions, old_seconds, old_fractions);
			printf("timer = %f (million ops per second: %u, or %f cycles) early out \n", time, (uint)((double)i / time) / 1000000, (double)4000000000 / ((double)i / time));

			for (i = 0; i < 10000000; i++)
				marshal_member_access_number(h, "bound", id, 0, MARSHAL_TYPE_REAL32, 1, &read_value, FALSE, NULL);
			imagine_current_time_get(&old_seconds, &old_fractions);
			for(i = 0; i < 100000000; i++)
				marshal_member_access_number(h, "bound", id, 0, MARSHAL_TYPE_REAL32, 1, &read_value, FALSE, NULL);
			imagine_current_time_get(&new_seconds, &new_fractions);
			time = imagine_delta_time_compute(new_seconds, new_fractions, old_seconds, old_fractions);
			printf("timer = %f (ops per second: %u, or %f cycles) late out\n", time, (uint)((double)i / time) / 1000000, (double)4000000000 / ((double)i / time));
	}
//	marshal_print(h, NULL, FALSE);
	exit(0);
	return;
}
