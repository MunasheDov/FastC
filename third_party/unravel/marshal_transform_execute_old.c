
#include <string.h>
#include "forge.h"
#include "marshal.h"

#ifdef DEPRECATED

uint marshal_transform_decompress(uint8 *ops, uint8 bits, size_t *size)
{
	switch(bits & 3)
	{
		case 0 :
			*size = 0;
		return 0;
		case 1 :
			*size = (uint32)ops[0] + 1;
		return 1;
		case 2 :
			*size = (uint32)ops[0] | ((uint32)ops[1]) << 8;
		return 2;
		case 3 :
			*size = (uint32)ops[0] | ((uint32)ops[1]) << 8 | ((uint32)ops[2]) << 16 | ((uint32)ops[3]) << 8;
		return 4;
	}
	return 0;
}

uint marshal_transform_indirection_data_unpack(uint8 *buffer, MarshalTransformIndirectionData *data, boolean memory)
{
	size_t size;
	uint pos = 3;
	data->expected_type = (uint32)buffer[1] | (((uint32)buffer[2] & 0x3) << 8);
	data->has_indirection = !!(buffer[0] & 1);
	pos += marshal_transform_decompress(&buffer[pos], *buffer >> 2, &size);
	data->vector = (uint)size;
	if(buffer[0] & 2) /* memory */
	{
		memcpy(&data->layout, &buffer[pos], sizeof(data->layout));
		pos += sizeof(data->layout);
	}else
	{
		if(memory)
		{
			if(data->has_indirection)
				data->layout.size_of = sizeof(void *);
			else if(MARSHAL_TYPE_IS_ENUM(data->expected_type))
				data->layout.size_of = sizeof(int);
			else
				data->layout.size_of = marshal_type_size[data->expected_type];
		}else
		{
			if(data->has_indirection)
				data->layout.size_of = sizeof(uint32);
			else if(MARSHAL_TYPE_IS_ENUM(data->expected_type))
				data->layout.size_of = sizeof(uint8);
			else
				data->layout.size_of = marshal_type_size[data->expected_type];
			data->layout.alignmnet = 0;
		}
		data->layout.counter_offset = data->layout.type_offset = ~0;
	}
	return pos;
}


boolean marshal_transform_union_from(MarshalHandleHeader *h, MarshalTransformIndirectionData *data, uint *buffer)
{
	void (*convert_func)(void* read, void* write, MarshalConvertParam * param);
	char *name, *comment;
	uint8 *b, *end;
	uint32 unit, select;
	size_t size_of;
	uint indirection;
	void *default_value;
	convert_func = marshal_generated_lookup_table[MARSHAL_TYPE_UINT32 | ((uint)data->layout.type_type << 4)];								
	convert_func(&buffer[data->layout.type_offset], &select, NULL);
	
	if((b = marshal_handle_parse_union_find(h, data->expected_type)) == NULL)
	{
		printf("Marshal ERROR: NO UNION FOUND"); 
		return FALSE;
	}
	end = b + MARSHAL_PACK_STRUCT_SIZE_GET(b);
	size_of = 0;
	for(b += MARSHAL_STRUCT_HEADER_SIZE(b); b < end;)
	{
		printf("Marshal error this function is not ok.\n");
		b += marshal_member_unpack(b, &data->expected_type, &data->vector, &name, &unit, &default_value, &comment);
		if(unit == select)
			return TRUE;
	}
	return FALSE;
}


boolean marshal_transform_union_to(MarshalHandleHeader *from, MarshalHandleHeader *to, MarshalTransformIndirectionData *data, MarshalTypeID input_type, uint32 array_length, uint8 *base_to_pointer)
{
	void (*convert_func)(void* read, void* write, MarshalConvertParam * param);
	MarshalTypeID type, found_type = ~0;
	char *from_name, *name, *comment;
	uint indirection = 0, i;
	uint8 *b, *start, *end;
	uint32 unit, vector, weight, best = ~0;
	uint32 found_indirection = ~0, found_unit, found_vector;
	size_t size_of, alignment;
	void *default_value;	
	if((b = marshal_handle_parse_union_find(to, data->expected_type)) == NULL)
	{
		printf("Marshal ERROR: NO UNION FOUND"); 
		return FALSE;
	}

	end = b + MARSHAL_PACK_STRUCT_SIZE_GET(b);
	start = b + MARSHAL_STRUCT_HEADER_SIZE(b);

	best = 0x81000000;

	if(input_type >= MARSHAL_TYPE_CUSTOM_ID_START)
	{

		printf("Not yet implemented!!!");
	/*
		from_name = marshal_print_type_name(from, input_type);
		for(b = start; b < end;)
		{
			b += marshal_member_unpack(b, &type, &indirection, &size_of, &vector, &name, &unit, &default_value, &comment);
			if(type >= MARSHAL_TYPE_CUSTOM_ID_START &&
			   (type & MARSHAL_TYPE_CUSTOM_ID_MASK) == (input_type & MARSHAL_TYPE_CUSTOM_ID_MASK))
			{
				weight = 0x81000000;
				for(i = 0; name[i] == from_name[i] && from_name[i] != 0; i++);
				if(name[i] == from_name[i])	
					weight = 256;
				else
				{
					name = marshal_print_type_name(from, input_type);
					for(i = 0; name[i] == from_name[i] && from_name[i] != 0; i++);
					if(name[i] == from_name[i])	
						weight = 256;
				}
				if(weight != 0x81000000)
				{
					if(data->vector >= array_length)
						weight += 8;
					else if(!indirection)
						weight -= 4;
					if(weight < best)
					{
						best = weight;
						found_type = type;
						found_indirection = indirection, 
						found_unit = unit, 
						found_vector = vector;
					}
				}
			}
		}
		if(best < 0x80000000)
		{
			if(data->vector >= array_length)
				weight += 8;
			else if(!indirection)
				weight -= 4;
			if(weight < best)
			{
				best = weight;
				found_type = type;
				found_indirection = indirection, 
				found_unit = unit, 
				found_vector = vector;
			}
		}*/
	}
	if(best > 0x80000000)
	{
		if(MARSHAL_TYPE_IS_ENUM_ORDERD(input_type))
			input_type = MARSHAL_TYPE_UINT8;
		else if(MARSHAL_TYPE_IS_ENUM_UNORDERD(input_type))
			input_type = MARSHAL_TYPE_INT64;
	}

	if(input_type >= MARSHAL_TYPE_BOUND_UINT8 && input_type <= MARSHAL_TYPE_BOUND_UINT64)
	{
		for(b = start; b < end;)
		{
			
		printf("Marshal error this function is not ok.\n");
				b += marshal_member_unpack(b, &type, &vector, &name, &unit, &default_value, &comment);
			weight = 0x81000000;
			if(type >= MARSHAL_TYPE_BOUND_UINT8 && type <= MARSHAL_TYPE_BOUND_UINT64)
			{
				if(type >= input_type)
					weight = 256 + 4 + input_type - type;
				else
					weight = 256 + type - input_type;
			}else if(type >= MARSHAL_TYPE_REAL16 && type <= MARSHAL_TYPE_REAL64)
			{
				weight = 128 + type - MARSHAL_TYPE_REAL64;
			}else if(type >= MARSHAL_TYPE_INT8 && type <= MARSHAL_TYPE_UINT64)
			{
				if(type >= input_type)
					weight = 64 + 4 + input_type - type;
				else
					weight = 64 + type - input_type;
			}else if(type >= MARSHAL_TYPE_BOOLEAN)
				weight = 32;
			else if(type >= MARSHAL_TYPE_TEXT)
				weight = 16;

			if(weight < 0x80000000)
			{
				if(data->vector >= array_length)
					weight += 8;

				if(weight < best)
				{
					best = weight;
					found_type = type;
					found_unit = unit;
					found_vector = vector;
				}
			}
		}
	}
	else if(input_type < MARSHAL_TYPE_END_OF_INTEGERS)
	{
		for(b = start; b < end;)
		{
			b += marshal_member_unpack(b, &type, &vector, &name, &unit, &default_value, &comment);
			weight = 0x81000000;
			if(input_type < MARSHAL_TYPE_END_OF_INTEGERS)
			{

				if((type & 3) >= (input_type & 3))
					weight = 256 + 4 + (input_type & 3) - (type & 3);
				else
					weight = 256 + (type & 3) - (input_type & 3);
				if(input_type < MARSHAL_TYPE_UINT8 && type >= MARSHAL_TYPE_UINT8)
					weight -= 1;
			}else if(type >= MARSHAL_TYPE_REAL16 && type <= MARSHAL_TYPE_REAL64)
			{
				weight = 128 + type - MARSHAL_TYPE_REAL64;
			}else if(type >= MARSHAL_TYPE_BOOLEAN)
				weight = 32;
			else if(type >= MARSHAL_TYPE_TEXT)
				weight = 16;

			if(weight < 0x80000000)
			{
				if(data->vector >= array_length)
					weight += 8;
				if(weight < best)
				{
					best = weight;
					found_type = type;
					found_indirection = indirection;
					found_unit = unit;
					found_vector = vector;
				}
			}
		}
	}else
	{
		for(b = start; b < end;)
		{
			b += marshal_member_unpack(b, &type,  &vector, &name, &unit, &default_value, &comment);
			if(type == input_type)
			{
				weight = 1;
				if(data->vector >= array_length)
					weight += 8;
				else if(!indirection)
					weight -= 4;
				if(weight < best)
				{
					best = weight;
					found_type = type;
					found_indirection = indirection;
					found_unit = unit;
					found_vector = vector;
				}
			}
		}
	}
	if(found_type == ~0)
		return FALSE;
	data->expected_type = found_type;
	data->has_indirection = found_indirection;
	if(!found_indirection && vector < data->vector)
		data->vector = vector;

	convert_func = marshal_generated_lookup_table[(MARSHAL_TYPE_UINT32 << 4) | (uint)data->layout.type_type];
	convert_func(&found_unit, &base_to_pointer[data->layout.type_offset], NULL);
	return TRUE;
}


uint marshal_transform_execute_convert(MarshalHandleHeader *from, MarshalHandleHeader *to, MarshalTypeID from_type, MarshalTypeID to_type, size_t array_length, size_t allocation_size, uint8 *read, uint8 *write, boolean from_memory, boolean to_memory)
{
	void (*convert_func)(void *read, void *write, MarshalConvertParam *param);
	MarshalConvertParam param;
	size_t type_size;
	if(read == NULL)
	{
		return 0;
	}else if(to_type == MARSHAL_TYPE_TEXT) // struct struct.
	{
		return marshal_convert_text(write, allocation_size, from, read, array_length, from_type);
	}else if(MARSHAL_TYPE_IS_ENUM(from_type))
	{
		if(MARSHAL_TYPE_IS_ENUM(to_type))
		{
			if(from_memory)
			{
				if(to_memory)
				{
					marshal_convert_enum_memory_memory_enum_to_enum(from, to, read, write, array_length, from_type, to_type);
					array_length += sizeof(int);
				}else
					marshal_convert_enum_memory_marshal_enum_to_enum(from, to, read, write, array_length, from_type, to_type);
			}else
			{
				if(to_memory)
				{
					marshal_convert_enum_marshal_memory_enum_to_enum(from, to, read, write, array_length, from_type, to_type);
					array_length += sizeof(int);
				}else
					marshal_convert_enum_marshal_marshal_enum_to_enum(from, to, read, write, array_length, from_type, to_type);
			}
		}else
			marshal_convert_enum_enum_to_value(from, to, read, write, array_length, from_type, to_type, from_memory);
		return array_length;
	}				
	else if(MARSHAL_TYPE_IS_ENUM(to_type))
	{
		marshal_convert_enum_value_to_enum(from, to, read, write, array_length, from_type, to_type);
		return array_length;
	}				
	else if(to_type == from_type)
	{
		array_length <<= marshal_type_shift[to_type];
		if(allocation_size > array_length)
			allocation_size = array_length;
		memcpy(write, read, allocation_size);
		return allocation_size;						
	}else if(to_type < MARSHAL_TYPE_END_OF_NUMBERS &&
			from_type < MARSHAL_TYPE_END_OF_NUMBERS)
	{
		convert_func = marshal_generated_lookup_table_vector[from_type | (to_type << 4)];
		allocation_size >>= marshal_type_shift[to_type];
		if(allocation_size < array_length)
			param.size = allocation_size;
		else
			param.size = array_length;
		convert_func(read, write, &param);			
		return param.size << marshal_type_shift[to_type];
	}
	return 0;
}


/*
{
	if(from_memory)
	{
		if(from_indirection || !from_type_known)
			from_layout = unpack;
		if(!from_type_known)
		{
			// find active type!
			from_type = set;
			indirection = set;
			array_length = set;
		}
		if(indirection)
		{
			array_length = set;
			read = lookup;
		}
	}else
	{
		if(indirection) 
		{
			read = lookup;
			if(!from_type_known)
				from_type = set;
			else
			{
				from_type = unpack;
				verify!
			}
		}else
		{
			// the instruction should be known at compile time
		}
	}

	if(to_memory)
	{
		if(to_indirection || !to_type_known)
			to_layout = unpack;
		if(!to_type_known)
		{
			to_type = choose(from_type);
			to_indirection =
			to_vector = 
		}else if(!from_type_known)
			to_type = unpack;
		
		if(to_indirection)
			write = malloc();
		else
			write = &buffer[offset];
	}else
	{
		if(to_indirection)
		{
			free_allocation()
			if(to_type_known)
				to_type = unpack;
			else
				to_type = from_type;
			write = mallocate_allocation(to_type, read_length);
			array_length = read_length;
		}else
		{
			if(!from_type_known)
				to_type = unpack;
			write = &buffer[offset];
			if(array_length > read_length)
				array_length = read_length;
		}
	}
	if(!from_type_known || !to_type_known)
		encude_new_instruction(from_type, to_type);
}

{
	if(from_memory)
	{
		if(from_indirection || !from_type_known)
			from_layout = unpack;
	}else
	{
		if(from_indirection && from_type_known)
			from_type = unpack;
	}

	if(to_memory)
	{
		if(to_indirection || !to_type_known)
			to_layout = unpack;
		if(to_type_known && !from_type_known)
			to_type = unpack;
	}else
	{
		if(to_indirection)
		{
			if(to_type_known)
				to_type = unpack;

		}else
		{
			if(!from_type_known)
				to_type = unpack;
		}
	}
}
*/





uint marshal_transform_execute(MarshalHandleHeader *from, MarshalHandleHeader *to, uint8 *instructions, uint instruction_count, uint32 instruction_start, uint8 *from_pointer, uint8 *to_pointer, boolean from_memory, boolean to_memory)
{
	void (*convert_func)(void *read, void *write, MarshalConvertParam *param);
	const uint64 max_count_size[] = {127, 32767, 2147483647, 9223372036854775807, 255, 65535,4294967295, 18446744073709551615};
	MarshalTransformIndirectionData indirection_from, indirection_to;
	MarshalConvertParam param;
	MarshalAllocationID allocation_id;
	MarshalTypeID type;
	size_t offset, array_length, array, from_offset, dummy, content_size, travel, max_size, allocation_size, dummy_alignment, from_type_sizeof, to_type_sizeof;
	uint8 *op, op_type, op_read, *to_pointer_start, *read, *write, *pointer, *params, param_buffer[8];
	char string_buffer[64];
	uint32 from_array_length;
	int32 select;
	uint i, j, indirection, param_pos;
	op = &instructions[instruction_start];
	to_pointer_start = to_pointer;
	params = param_buffer;

	printf("Base pointers: read %p write %p\n", from_pointer, to_pointer);
	while(TRUE)
	{
#ifdef MARSHAL_INSERT_DEBUG_INSTRUCTIONS 
		if(*op != MARSHAL_TID_NEW_INSTRUCTION)
			printf("Marshal Error: Missing debug instruction MARSHAL_TID_NEW_INSTRUCTION\n");
		op++;
		printf("%s ", op);
		while(*op != '\0')
			*op++;
		op++;
#endif
		if(((op_read = *op++) & 15) == MARSHAL_TIS_END)
			return 0;		
		op_type = *op++;					
#ifdef MARSHAL_TANSFORM_EXECUTION_DEBUG_PRINT
		printf("instruction[%u] code %s offset: %u\n", (uint)(op - &instructions[instruction_start]) - 1, marshal_transform_instruction_names[op_read & 15], (uint)(to_pointer - to_pointer_start));
#endif
		if((op_read & 15) == MARSHAL_TIS_DYNAMIC_STRUCT &&
		   (uint)(op - &instructions[instruction_start]) - 1 == 61)
			op_read += 0;

		op += marshal_transform_decompress(op, (op_read >> 6) & 3, &travel);
		op += marshal_transform_decompress(op, (op_type >> 4) & 3, &from_offset);
		op += marshal_transform_decompress(op, (op_type >> 6) & 3, &array_length);

		op_read &= 63; // mask out the last 2 bits. 
		read = &from_pointer[from_offset];
		printf(" Read offset %u\n", from_offset);
		write = to_pointer;	

		if(op_type & MARSHAL_TIB_UNKNON_TYPE_FROM)
			printf(" Unknown_from");
		if(op_type & MARSHAL_TIB_UNKNON_TYPE_TO)
			printf(" Unknown_to");
		if(op_type & MARSHAL_TIB_INDIRECTION_FROM)
			printf(" Indirection_from");
		if(op_type & MARSHAL_TIB_INDIRECTION_TO)
			printf(" Indirection_to");
		printf("op_type = %u\n", op_type & 15);
		allocation_size = travel;
		indirection_from.expected_type = 5555;
		if(from->memory_layout)
		{
			if((op_type & MARSHAL_TIB_INDIRECTION_FROM) || (op_type & MARSHAL_TIB_UNKNON_TYPE_FROM))
			{
#ifdef MARSHAL_INSERT_DEBUG_INSTRUCTIONS 
				if(*op++ != MARSHAL_TID_LAYOUT_FROM)
					printf("Marshal Error: Missing debug instruction MARSHAL_TID_LAYOUT_FROM\n");
#endif 
				memcpy(&indirection_from.layout, op, sizeof(MarshalMemoryLayout));
				op += sizeof(MarshalMemoryLayout);
			}
		}
		if(op_read == MARSHAL_TIS_TYPE_TO_TEXT_BUFFER ||
			op_read == MARSHAL_TIS_ENUM_TO_VALUE ||
			op_read == MARSHAL_TIS_VALUE_TO_ENUM ||
			op_read == MARSHAL_TIS_ENUM_TO_ENUM ||	
		    op_read == MARSHAL_TIS_DYNAMIC_STRUCT ||
			((op_type & MARSHAL_TIB_INDIRECTION_FROM) && !(op_type & MARSHAL_TIB_UNKNON_TYPE_FROM)) ||
		    (!from->memory_layout && (op_type & MARSHAL_TIB_UNKNON_TYPE_TO)))
		{
#ifdef MARSHAL_INSERT_DEBUG_INSTRUCTIONS 
			if(*op++ != MARSHAL_TID_TYPE_FROM)
				printf("Marshal Error: Missing debug instruction MARSHAL_TID_TYPE_FROM\n");
#endif 
				indirection_from.expected_type = *op++;
				indirection_from.expected_type |= (uint32)(*op++) << 8;
		}
		indirection_to.expected_type = indirection_from.expected_type;
		if(to->memory_layout)
		{
			if((op_type & MARSHAL_TIB_INDIRECTION_TO) || (op_type & MARSHAL_TIB_UNKNON_TYPE_TO))
			{
#ifdef MARSHAL_INSERT_DEBUG_INSTRUCTIONS 
				if(*op++ != MARSHAL_TID_LAYOUT_TO)
					printf("Marshal Error: Missing debug instruction MARSHAL_TID_LAYOUT_TO\n");
#endif 
				memcpy(&indirection_to.layout, op, sizeof(MarshalMemoryLayout));
				op += sizeof(MarshalMemoryLayout);
			}
		}
		if(op_read == MARSHAL_TIS_ENUM_TO_VALUE ||
			op_read == MARSHAL_TIS_VALUE_TO_ENUM ||
			op_read == MARSHAL_TIS_ENUM_TO_ENUM ||
		    op_read == MARSHAL_TIS_DYNAMIC_STRUCT ||
			(to->memory_layout && (op_type & (MARSHAL_TIB_INDIRECTION_TO | MARSHAL_TIB_UNKNON_TYPE_TO | MARSHAL_TIB_UNKNON_TYPE_FROM))) ||
			(!to->memory_layout && (op_type & MARSHAL_TIB_INDIRECTION_TO) && !(op_type & MARSHAL_TIB_UNKNON_TYPE_TO)) ||
			(!to->memory_layout && !(op_type & MARSHAL_TIB_INDIRECTION_TO) && (op_type & MARSHAL_TIB_UNKNON_TYPE_FROM))) 
		{
#ifdef MARSHAL_INSERT_DEBUG_INSTRUCTIONS 
			if(*op++ != MARSHAL_TID_TYPE_TO)
				printf("Marshal Error: Missing debug instruction MARSHAL_TID_TYPE_TO\n");
#endif 
			indirection_to.expected_type = *op++;
			indirection_to.expected_type |= (uint32)(*op++) << 8;
		}else if(op_read == MARSHAL_TIS_TYPE_TO_TEXT_BUFFER)
			indirection_to.expected_type = MARSHAL_TYPE_TEXT;
		if((op_type & MARSHAL_TIB_INDIRECTION_FROM) && (op_type & MARSHAL_TIB_INDIRECTION_TO))
			op_type += 0;

		if(op_type & (MARSHAL_TIB_UNKNON_TYPE_FROM | MARSHAL_TIB_UNKNON_TYPE_TO | MARSHAL_TIB_INDIRECTION_FROM | MARSHAL_TIB_INDIRECTION_TO))
		{
			if(from->memory_layout)
			{
				read = &from_pointer[from_offset];
				if(op_type & MARSHAL_TIB_UNKNON_TYPE_FROM)
				{
					op_type &= !MARSHAL_TIB_INDIRECTION_FROM;
					
					if(indirection_from.layout.type_offset != ~0)
					{
						convert_func = marshal_generated_lookup_table[MARSHAL_TYPE_INT32 | (indirection_from.layout.type_type << 4)];
						convert_func(&to_pointer_start[indirection_from.layout.type_offset], &select, NULL);

						if(!marshal_transform_type_match_union_type_lookup(from,  select, &indirection_from.expected_type, &indirection, &from_array_length))
							read = NULL;
					}else
					   read = NULL;
				}
				if(op_type & MARSHAL_TIB_INDIRECTION_FROM)
				{
					memcpy(&read, &from_pointer[from_offset], sizeof(void *));
					if(read != NULL)
					{
						if(indirection_from.layout.counter_offset != ~0) // TEXT ???? FIX ME
						{
							convert_func = marshal_generated_lookup_table[MARSHAL_TYPE_UINT32 | ((uint)indirection_from.layout.counter_type << 4)];
							convert_func(&from_pointer[indirection_from.layout.counter_offset], &from_array_length, NULL);
							if(array_length == 0 || from_array_length < array_length)
								array_length = from_array_length;
						}else if(indirection_from.expected_type == MARSHAL_TYPE_TEXT)
						{
							if(array_length == 0)
							{
								for(array_length = 0; read[array_length] != '\0'; array_length++);
								array_length++;
							}else
							{
								array_length--;
								for(from_array_length = 0; read[from_array_length] != '\0' && from_array_length < array_length; from_array_length++);
								array_length = from_array_length + 1;
							}
						}else
							array_length = 1;
					}
				}
			}else
			{
				if((op_type & MARSHAL_TIB_INDIRECTION_FROM)) 
				{
					memcpy(&allocation_id, &from_pointer[from_offset], sizeof(uint32)); // need offset here
					if(allocation_id != MARSHAL_ALLOCATION_NULL && 
						(read = marshal_allocation_get(from, allocation_id, &content_size, &type, NULL, NULL)) != NULL &&
						(type == indirection_from.expected_type || indirection_from.expected_type == MARSHAL_TYPE_POINTER_NUMBER))
					{
						indirection_from.expected_type = type;
						from_type_sizeof = marshal_type_sizeof(from, type);
						from_array_length = content_size / from_type_sizeof;
						if(array_length == 0 || from_array_length < array_length)
							array_length = from_array_length;
					}else
						read = NULL;
				}else
				{
					printf("Something should go here!");
					read = &from_pointer[from_offset];
					// the instruction should be known at compile time
				}
			}

			if(to->memory_layout)
			{
		
				if(op_type & MARSHAL_TIB_UNKNON_TYPE_TO)
				{
					uint32 indirection;
					int32 select = 0;
					op_type &= ~MARSHAL_TIB_INDIRECTION_TO;
					if(marshal_transform_type_match_union(to, &indirection_to.expected_type, from, indirection_from.expected_type, &indirection, &select, TRUE))
					{
						if(indirection)
							op_type |= MARSHAL_TIB_INDIRECTION_TO;
						if(indirection_to.layout.type_offset != ~0)
						{
							convert_func = marshal_generated_lookup_table[(MARSHAL_TYPE_INT32 << 4) | indirection_to.layout.type_type];
							convert_func(&select, &to_pointer_start[indirection_to.layout.type_offset], NULL);
						}
					}
				}
		
				if(op_type & MARSHAL_TIB_INDIRECTION_TO)
				{
					uint64 size64;
					memcpy(&write, to_pointer, sizeof(void *));
					if(MARSHAL_TYPE_IS_STRUCT(indirection_to.expected_type))
						to_type_sizeof = indirection_to.layout.size_of;
					else if(indirection_to.expected_type >= MARSHAL_TYPE_CUSTOM_ID_START)
						to_type_sizeof = sizeof(int);
					else
						to_type_sizeof = marshal_type_size[indirection_to.expected_type];



					if(write != NULL)
					{
						if(indirection_to.expected_type != MARSHAL_TYPE_TEXT)
						{
							if(indirection_to.layout.counter_offset != ~0)
							{
								convert_func = marshal_generated_lookup_table[MARSHAL_TYPE_UINT64 | (indirection_to.layout.counter_type << 4)];
								convert_func(&to_pointer_start[indirection_to.layout.counter_offset], &size64, NULL);
								if(array_length > max_count_size[indirection_to.layout.counter_type])
								{
									array_length = max_count_size[indirection_to.layout.counter_type];
									allocation_size = array_length * to_type_sizeof;
								}
							}else
							{
								size64 = 1;
								allocation_size = to_type_sizeof;
							}

						}else
						{
							allocation_size = marshal_convert_text_length(from, read, array_length, indirection_from.expected_type);
							for(size64 = 0; write[size64]; size64++);
							size64++;
						}
						if(allocation_size != (uint)size64 * to_type_sizeof)
						{
							free(write);

							if(allocation_size != 0)	
								write = calloc(allocation_size, 1);
							else
								write = NULL;
						}
					}else if(read != NULL)	
					{
						if(indirection_to.expected_type != MARSHAL_TYPE_TEXT)
						{
							if(indirection_to.layout.counter_offset == ~0)
								array_length = 1;
							else 
								if(array_length > max_count_size[indirection_to.layout.counter_type])
									array_length = max_count_size[indirection_to.layout.counter_type];
							size64 = array_length;
							allocation_size = array_length * to_type_sizeof;
						}else
						{
							if(indirection_from.expected_type != MARSHAL_TYPE_TEXT)
								allocation_size = marshal_convert_text_length(from, read, array_length, indirection_from.expected_type);
							else
								allocation_size = array_length;
						}
						write = calloc(allocation_size, 1);
					}else
						write = NULL;
					memcpy(to_pointer, &write, sizeof(void *));	
					if(indirection_to.layout.counter_offset != ~0)
					{
						if(write == NULL)
							size64 = 0;
						convert_func = marshal_generated_lookup_table[(MARSHAL_TYPE_UINT64 << 4) | (uint)indirection_to.layout.counter_type];
						convert_func(&size64, &to_pointer_start[indirection_to.layout.counter_offset], NULL);	
					}
				}
			}else
			{
				if(read == NULL)
					op_read = MARSHAL_TIS_MEMSET;
				else
				{
					if(op_type & MARSHAL_TIB_INDIRECTION_TO)
					{			
						memcpy(&allocation_id, to_pointer, sizeof(MarshalAllocationID)); 
						write = NULL;
						to_type_sizeof = marshal_type_sizeof(to, indirection_to.expected_type);
						allocation_size = to_type_sizeof * array_length;
						if(allocation_id != MARSHAL_ALLOCATION_NULL && 
							(write = marshal_allocation_get(to, allocation_id, &content_size, &type, NULL, NULL)) != NULL &&
							(type == indirection_to.expected_type))
						{		
						
							indirection_from.expected_type = type;
							if(allocation_size != content_size)
							{
								if(allocation_size == 0)
								{
									marshal_allocation_free(to, allocation_id);
									write = NULL;
									allocation_id = MARSHAL_ALLOCATION_NULL;
								}else
									write = marshal_allocation_reallocate(to, array_length, allocation_id, FALSE);
							}
						}else
						{
							if(write != NULL)
								marshal_allocation_free(to, allocation_id);
							if(array_length == 0)
							{
								write = NULL;
								allocation_id = MARSHAL_ALLOCATION_NULL;
							}
							else
								write = marshal_allocation_allocate(to, array_length, indirection_to.expected_type, &allocation_id, NULL, 1, FALSE);						
							memcpy(to_pointer, &allocation_id, sizeof(MarshalAllocationID)); 
						}
					}else
						write = to_pointer;
				}
			}
			if(op_type & (MARSHAL_TIB_UNKNON_TYPE_FROM | MARSHAL_TIB_UNKNON_TYPE_TO))
			{
				op_read = marshal_transform_transfer_instruction(indirection_from.expected_type, indirection_to.expected_type, array_length, param_buffer, &param_pos);
				params = param_buffer;
			}else
				params = op;

		}else
			params = op;
		param_pos = 0;




		switch(op_read)
		{
			case MARSHAL_TIS_SKIP :				
			break;
			case MARSHAL_TIS_MEMSET : 
				if(write != NULL)
					memset(write, 0, travel);
			break;
			case MARSHAL_TIS_MEMCPY_FROM_SOURCE :
				if(write != NULL)
				//	printf("MARSHAL_TIS_MEMCPY_FROM_SOURCE allocation_size %u\n", (uint)allocation_size);
					memcpy(write, read, allocation_size);
			break;
			case MARSHAL_TIS_MEMCPY_FROM_DEFAULT :
				if(write != NULL)
					memcpy(write, marshal_handle_memory_find(to, MARSHAL_BT_STRUCT, from_offset, &dummy), travel);
			break;
			case MARSHAL_TIS_MEMCPY_FROM_INSTRUCTIONS :
				if(write != NULL)
					memcpy(&to_pointer_start[travel], params, from_offset);
				param_pos = from_offset;
				travel = 0;
			break;
			case MARSHAL_TIS_TYPE_CONVERT :
				if(write != NULL)
				{
					convert_func = marshal_generated_lookup_table[*params];
					convert_func(read, write, NULL);
				}
				param_pos = 1;
			break;
			case MARSHAL_TIS_TYPE_CONVERT_VECTOR :
				if(write != NULL)
				{
					convert_func = marshal_generated_lookup_table_vector[*params];
					param.size = travel >> marshal_type_shift[*params & 15];
					convert_func(read, write, &param);
				}
				param_pos = 1;
			break;
			case MARSHAL_TIS_DYNAMIC  :			
			break;
			case MARSHAL_TIS_DYNAMIC_STRUCT :
			/*	op_read = *op++;
				to_pointer += marshal_transform_execute_marshal_to_marshal_indirection(from, to, offsets[0], &from_pointer[offsets[1]], to_pointer, 
																						op_read & 3, 
																						(op_read >> 2) & 3,
																						(uint)op[0] | (((uint)op_read << 4) & (3 << 8)), 
																						(uint)op[1] | (((uint)op_read << 6) & (3 << 8)), (uint)op[2] | ((uint)op[3] << 8) | ((uint)op[4] << 16));
				op += 5;*/

				j =  marshal_transform_work_order_find(indirection_from.expected_type, indirection_to.expected_type, instructions, instruction_count);
				if(j != ~0 && read != NULL && write != NULL)
				{
					printf("Entering instructions for type %u to type %u. (%s %s) ------------\n", indirection_from.expected_type, indirection_to.expected_type, marshal_type_name(from, indirection_from.expected_type), marshal_type_name(to, indirection_to.expected_type));
					printf("read address %p\n", read);
					for(i = 0; i < array_length; i++)
						marshal_transform_execute(from, to, instructions, instruction_count, j, &read[i * indirection_from.layout.size_of], &write[i * indirection_to.layout.size_of], from_memory, to_memory);
					printf("exiting----------------------------------------------------\n");
				}
			break;
			case MARSHAL_TIS_TYPE_TO_TEXT_BUFFER :
				marshal_convert_text(write, allocation_size, from, read, array_length, indirection_from.expected_type);
			break;
			case MARSHAL_TIS_TYPE_TO_TEXT_POINTER :
			{
				MarshalAllocationID allocation_id;
				char string_buffer[64], *sp, *from_string;
				size_t string_size;
				type = params[0];
				type |= (((uint)(params[1]) & 0x3) << 8);
				param_pos = 2;
				if(type < MARSHAL_TYPE_END_OF_NUMBERS)
				{
					marshal_convert_text_from_number(string_buffer, type, &from_pointer[from_offset]);
					from_string = string_buffer;
				}else if(type == MARSHAL_TYPE_TEXT)
					from_string = from_pointer;
				else if(MARSHAL_TYPE_IS_ENUM_ORDERD(type))
					from_string = marshal_pack_enum_enum_get(marshal_handle_parse_enum_find(from, type), 1);
				else
					from_string = marshal_pack_enum_enum_get(marshal_handle_parse_enum_find(from, type), 1);
				for(string_size = 0; from_string[string_size] != '\0'; string_size++);
				string_size++;
				if(*instructions & 2) // to memory is encoded in first header instruction
				{
					sp = malloc(string_size);
					memcpy(to_pointer, &sp, sizeof(from_string));
					to_pointer += sizeof(from_string);
				}else
				{							
					sp = marshal_allocation_allocate_raw(to, string_size, MARSHAL_TYPE_TEXT, &allocation_id, NULL, 1);
					memcpy(to_pointer, &allocation_id, sizeof(allocation_id));
					to_pointer += sizeof(allocation_id);
				}
				memcpy(sp, from_string, string_size);
			}
			break;
			case MARSHAL_TIS_VALUE_TO_ENUM :
				marshal_convert_enum_value_to_enum(from, to, read, write, travel, indirection_from.expected_type, indirection_to.expected_type);
			break;
			case MARSHAL_TIS_ENUM_TO_VALUE :
				marshal_convert_enum_enum_to_value(from, to, read, write, travel, indirection_from.expected_type, indirection_to.expected_type, from_memory);
			break;
			case MARSHAL_TIS_ENUM_TO_ENUM :
				marshal_convert_enum_marshal_marshal_enum_to_enum(from, to, read, write, travel, indirection_from.expected_type, indirection_to.expected_type);
			break;
		}

		if(params != param_buffer)
			op += param_pos;

		to_pointer += travel;
	}
}


boolean marshal_transform_old(MarshalInstructionCache *cache, MarshalHandleHeader *from, MarshalHandleHeader *to, uint8 *from_buffer, uint8 *to_buffer)
{
	size_t content_size;
	MarshalTypeID type;
	uint8 *data, *instructions;
#ifdef MARSHAL_DEBUG
	if(cache == NULL)
	{		
		printf("Marshal Error: Marshal translation called with a NULL cache.\n");
		return FALSE;
	}


	if((from_buffer != NULL) != (cache->from_memory != 0))
	{		
		printf("Marshal Error: Marshal translation cache has the wrong input type\n");
		return FALSE;
	}
	if((to_buffer != NULL) != (cache->to_memory != 0))
	{		
		printf("Marshal Error: Marshal translation cache has the wrong output type\n");
		return FALSE;
	}
#endif
	if(from_buffer == NULL)
		from_buffer = marshal_allocation_get(from, MARSHAL_ALLOCATION_ROOT_ID, &content_size, &type, NULL, NULL);
	if(from_buffer == NULL)
		return FALSE;
	if(to_buffer == NULL)
		to_buffer = marshal_allocation_get(to, MARSHAL_ALLOCATION_ROOT_ID, &content_size, &type, NULL, NULL);
	if(to_buffer == NULL)
		return FALSE;

#ifdef MARSHAL_TANSFORM_EXECUTION_DEBUG_PRINT
	printf("\n -------------------- Executing -------------------\n\n");
#endif;
	
	instructions = (uint8 *)&cache[1];
	marshal_transform_execute(from, to, instructions, cache->instruction_count, MARSHAL_TRANSFORM_WORK_ORDER_HEADER_SIZE, from_buffer, to_buffer, cache->from_memory, cache->to_memory);
	to->updated = TRUE;
	return TRUE;
}

#endif